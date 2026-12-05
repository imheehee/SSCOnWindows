/*
 * BTstack Transport Layer Implementation
 *
 * User-mode Bluetooth transport using BTstack + WinUSB.
 *
 * SPDX-License-Identifier: MIT
 */

#include "btstack_transport.h"
#include "diagnostics.h"

#define log_negotiation(...) log_negotiation_at(__func__, __VA_ARGS__)
#include <chrono>
#include <iterator>
#include <utility>
#include "connection_session.h"
#include "a760_diagnostics.h"
#include "winusb_a760_target.h"
#include "winusb_acl_status.h"
#include "console_style.h"
#include "codec_policy.h"
#include "airpods_protocol.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <memory>
#include <windows.h>

/* BTstack headers (C) — must come before our avdtp.h to avoid include guard collision */
extern "C" {
#include "btstack_config.h"
#include "btstack.h"
#include "btstack_run_loop_windows.h"
#include "hci_transport_usb.h"
#include "l2cap.h"
#include "classic/a2dp_source.h"
#include "classic/avdtp_source.h"
#include "classic/avrcp.h"
#include "classic/avrcp_controller.h"
#include "classic/avrcp_target.h"
#include "classic/sdp_server.h"
#include "classic/sdp_client.h"
#include "classic/sdp_client_rfcomm.h"
#include "classic/rfcomm.h"
#include "classic/btstack_link_key_db_memory.h"
#include "btstack_link_key_db_file.h"
#include "hci_dump.h"
#include "hci_dump_windows_stdout.h"
#include "hci_dump_windows_fs.h"
#include "btstack_chipset_realtek.h"
void ssc_avrcp_set_volume_rearm(int (*rearm)(uint16_t));
void ssc_avrcp_set_volume_trace(void (*trace)(uint16_t, const char *, uint8_t));
void ssc_a2dp_set_legacy_probe(uint16_t cid);
void ssc_a2dp_discover_incoming_now(uint16_t cid);
void ssc_hci_set_acl_accept_ready(int (*ready)(void));
void ssc_avdtp_set_response_observer(void (*observer)(uint16_t, uint8_t, uint8_t, uint8_t, const uint8_t *, uint16_t));
void ssc_avdtp_set_config_observer(void (*observer)(uint16_t, const uint8_t *, uint16_t));
void ssc_avdtp_set_reject_observer(void (*observer)(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t));
void ssc_a2dp_set_sep_observer(void (*observer)(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t));
}

#include "bt_adapter_enum.h"

#ifndef SSC_SOURCE_REVISION
#define SSC_SOURCE_REVISION "unknown"
#endif

/*
 * Vendor codec IDs (duplicated from avdtp.h to avoid enum conflicts
 * with BTstack's avdtp.h which defines the same AVDTP enumerator names)
 */
#define SSC_VENDOR_ID 0x00000075u /* Samsung Electronics */
#define SSC_CODEC_ID 0x0103u      /* Samsung Scalable Codec */
#define SSC_CAP_BASIC 0x0Cu       /* 44.1/48k at basic bitrates */
#define SSC_CAP_UHQ 0x0Eu         /* basic + 96k UHQ */

/* Singleton for static callback dispatch */
BtStackTransport *BtStackTransport::instance_ = nullptr;

/* HCI event callback registration (must be static/persistent) */
static btstack_packet_callback_registration_t hci_event_callback_registration;

/*
 * Cross-thread dispatch helper.
 * BTstack is NOT thread-safe.  All BTstack API calls must execute on
 * the BTstack run-loop thread.  We use btstack_run_loop_execute_on_main_thread()
 * to queue a callback, then wait on a Windows Event for completion.
 */
struct RunLoopRequest {
    btstack_context_callback_registration_t reg;
    HANDLE done_event;
    /* Per-request arguments (union-style, kept simple) */
    uint8_t u8_result;
    int int_result;
    /* Inquiry */
    uint8_t inquiry_duration;
    /* Connect */
    bd_addr_t addr;
    bool automatic;
    /* Configure */
    uint16_t config_a2dp_cid;
    uint8_t config_local_seid;
    uint8_t config_remote_seid;
    uint8_t config_info[adaptive::max_capability_size];
    uint8_t config_info_len;
    AudioCodec config_codec;
    avdtp_configuration_sbc_t sbc_config;
    avdtp_configuration_mpeg_aac_t aac_config;
    /* Start stream */
    uint16_t start_a2dp_cid;
    uint8_t start_local_seid;
};

/* Timeout constants */
static const uint32_t INIT_TIMEOUT_MS = 30000;
static const uint32_t CONNECT_TIMEOUT_MS = 30000; /* Must exceed HCI page timeout (~20s) */
static const uint32_t STREAM_TIMEOUT_MS = 10000;
static const uint32_t DISCONNECT_TIMEOUT_MS = 5000;

/* HCI error code to string (common codes) */
static const char *hci_error_string(uint8_t status) {
    switch (status) {
    case 0x00:
        return "Success";
    case 0x01:
        return "Unknown HCI Command";
    case 0x02:
        return "Unknown Connection Identifier";
    case 0x04:
        return "Page Timeout";
    case 0x05:
        return "Authentication Failure";
    case 0x06:
        return "PIN or Key Missing";
    case 0x07:
        return "Memory Capacity Exceeded";
    case 0x08:
        return "Connection Timeout";
    case 0x09:
        return "Connection Limit Exceeded";
    case 0x0B:
        return "ACL Connection Already Exists";
    case 0x0C:
        return "Command Disallowed";
    case 0x0D:
        return "Connection Rejected (Limited Resources)";
    case 0x0E:
        return "Connection Rejected (Security)";
    case 0x0F:
        return "Connection Rejected (Unacceptable BD_ADDR)";
    case 0x10:
        return "Connection Accept Timeout Exceeded";
    case 0x11:
        return "Unsupported Feature or Parameter Value";
    case 0x12:
        return "Invalid HCI Command Parameters";
    case 0x13:
        return "Remote User Terminated Connection";
    case 0x22:
        return "LMP Response Timeout / LL Response Timeout";
    default:
        return "Unknown";
    }
}

/*
 * Vendor codec capability blob format for AVDTP:
 *   [media_type(1)] [codec_type(1)=0xFF] [vendor_id(4 LE)] [codec_id(2 LE)] [config_bytes...]
 *
 * For registration with a2dp_source_create_stream_endpoint, we provide
 * the "media codec information" portion (after media_type and codec_type),
 * which is: [vendor_id(4)] [codec_id(2)] [codec_specific_caps...]
 */

/* Helper: write vendor ID (4 bytes LE) + codec ID (2 bytes LE) into buffer */
static void write_vendor_codec_id(uint8_t *buf, uint32_t vendor_id, uint16_t codec_id) {
    buf[0] = (uint8_t)(vendor_id & 0xFF);
    buf[1] = (uint8_t)((vendor_id >> 8) & 0xFF);
    buf[2] = (uint8_t)((vendor_id >> 16) & 0xFF);
    buf[3] = (uint8_t)((vendor_id >> 24) & 0xFF);
    buf[4] = (uint8_t)(codec_id & 0xFF);
    buf[5] = (uint8_t)((codec_id >> 8) & 0xFF);
}

/* Helper: extract vendor ID from codec info blob */
static uint32_t read_vendor_id(const uint8_t *info) {
    return (uint32_t)info[0] | ((uint32_t)info[1] << 8) |
           ((uint32_t)info[2] << 16) | ((uint32_t)info[3] << 24);
}

static uint16_t read_codec_id(const uint8_t *info) {
    return (uint16_t)info[4] | ((uint16_t)info[5] << 8);
}

/* ======================================================================== */
/* Construction / Destruction                                               */
/* ======================================================================== */

BtStackTransport::BtStackTransport() {
    init_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    connect_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    stream_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    start_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    disconnect_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    inquiry_event_ = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    cancel_event_ = CreateEventA(nullptr, TRUE, FALSE, nullptr); /* manual-reset */
    auto *reg = new btstack_context_callback_registration_t();
    memset(reg, 0, sizeof(*reg));
    media_trigger_reg_ = reg;
    media_timer_ = new btstack_timer_source_t{};
}

BtStackTransport::~BtStackTransport() {
    shutdown();
    CloseHandle(init_event_);
    CloseHandle(connect_event_);
    CloseHandle(stream_event_);
    CloseHandle(start_event_);
    CloseHandle(disconnect_event_);
    CloseHandle(inquiry_event_);
    CloseHandle(cancel_event_);
    delete static_cast<btstack_context_callback_registration_t *>(media_trigger_reg_);
    delete static_cast<btstack_timer_source_t *>(media_timer_);
}

/* ======================================================================== */
/* Initialization                                                           */
/* ======================================================================== */

void BtStackTransport::set_a760_experiment(A760Firmware firmware) {
    a760_firmware_ = std::move(firmware);
    product_id_ = 0;
}

bool BtStackTransport::init(const char *usb_path) {
    (void)usb_path; /* TODO: support specific USB device selection */

    if (instance_ != nullptr) {
        fprintf(stderr, "BTstack: Only one BtStackTransport instance is supported\n");
        return false;
    }
    instance_ = this;
    running_.store(true);

    /* Launch BTstack run loop in a dedicated thread */
    thread_handle_ = CreateThread(nullptr, 0,
                                  (LPTHREAD_START_ROUTINE)btstack_thread_proc, this, 0, nullptr);
    if (!thread_handle_) {
        fprintf(stderr, "BTstack: Failed to create run loop thread\n");
        running_.store(false);
        instance_ = nullptr;
        return false;
    }

    /* Wait for HCI to power on (poll-based to avoid event conflicts with BTstack run loop) */
    {
        uint32_t elapsed = 0;
        const uint32_t poll_interval = 100;
        const uint32_t timeout = a760_firmware_.device_path().empty() ? INIT_TIMEOUT_MS : 75000;
        while (elapsed < timeout && !a760_init_failed_.load()) {
            if (init_result_.load()) {
                fprintf(stderr, "BTstack: HCI ready after %lu ms\n", (unsigned long)elapsed);
                fflush(stderr);
                return true;
            }
            Sleep(poll_interval);
            elapsed += poll_interval;
        }
    }

    fprintf(stderr, "BTstack: HCI initialization timed out\n");
    shutdown();
    return false;
}

unsigned long __stdcall BtStackTransport::btstack_thread_proc(void *param) {
    auto *self = static_cast<BtStackTransport *>(param);

    /* Initialize BTstack memory pools (must be first!) */
    btstack_memory_init();

    /* Initialize BTstack run loop */
    btstack_run_loop_init(btstack_run_loop_windows_get_instance());

    const hci_dump_t *raw_dump = nullptr;
    if (!self->hci_dump_file_.empty()) {
        if (hci_dump_windows_fs_open(self->hci_dump_file_.c_str(), HCI_DUMP_PACKETLOGGER) == 0)
            raw_dump = hci_dump_windows_fs_get_instance();
    } else if (self->hci_dump_enabled_) {
        raw_dump = hci_dump_windows_stdout_get_instance();
    }

    // The exported connection log records numeric signaling only. Keep the
    // optional developer capture separate and omit legacy and SSP link keys.
    static const hci_dump_t *developer_dump = nullptr;
    developer_dump = raw_dump;
    static const hci_dump_t trace{
        [] { if (developer_dump && developer_dump->reset) developer_dump->reset(); },
        [](uint8_t type, uint8_t incoming, uint8_t *packet, uint16_t size) {
            if (type == HCI_ACL_DATA_PACKET && instance_) {
                const auto signal = connection_session::l2cap_connection_signal(packet, size);
                const auto direction = incoming ? "RX" : "TX";
                if (signal.code == 2 && (signal.psm == 1 || signal.psm == 0x19))
                    instance_->log_negotiation("L2CAP %s connect request: handle=0x%04X id=%u PSM=0x%04X SCID=0x%04X\n",
                                               direction, signal.handle, signal.id, signal.psm, signal.source_cid);
                if (signal.code == 2 && signal.psm == 0x19 && !incoming &&
                    instance_->security_stage_.load() == connection_session::SecurityStage::Profile)
                    instance_->log_negotiation("AVDTP L2CAP requested: peer Audio Sink SDP completed for outbound setup\n");
                if (signal.code == 3)
                    instance_->log_negotiation("L2CAP %s connect response: handle=0x%04X id=%u SCID=0x%04X DCID=0x%04X result=0x%04X status=0x%04X\n",
                                               direction, signal.handle, signal.id, signal.source_cid, signal.destination_cid,
                                               signal.result, signal.status);
            }
            if (!developer_dump || !developer_dump->log_packet) return;
            if (type == HCI_EVENT_PACKET && size && packet[0] == HCI_EVENT_LINK_KEY_NOTIFICATION) return;
            if (type == HCI_COMMAND_DATA_PACKET && size >= 2 && little_endian_read_16(packet, 0) == hci_link_key_request_reply.opcode) return;
            developer_dump->log_packet(type, incoming, packet, size);
        },
        [](int level, const char *format, va_list args) {
            if (developer_dump && developer_dump->log_message) developer_dump->log_message(level, format, args);
        }};
    hci_dump_init(&trace);

    fprintf(stderr, "BTstack: thread started, initializing HCI...\n");
    fflush(stderr);

    /* Auto-register all Realtek USB Bluetooth VID/PIDs from BTstack's firmware table.
     * This covers RTL8761B, RTL8822CU, and many third-party adapters. */
    {
        uint16_t num_rtk = btstack_chipset_realtek_get_num_usb_controllers();
        fprintf(stderr, "BTstack: Registering %u Realtek USB device(s)\n", num_rtk);
        for (uint16_t i = 0; i < num_rtk; i++) {
            uint16_t vid, pid;
            btstack_chipset_realtek_get_vendor_product_id(i, &vid, &pid);
            hci_transport_usb_add_device(vid, pid);
        }
    }
    /* Register OEM adapters (TP-Link, ASUS, etc.) that use Realtek chips
     * but have a different USB VID. See oem_table in bt_adapter_enum.cpp. */
    {
        const OemChipMapping *m = BtAdapterEnumerator::get_oem_table();
        for (; m->vid != 0; m++) {
            hci_transport_usb_add_device(m->vid, m->pid);
            fprintf(stderr, "BTstack: Registered OEM device %04X:%04X\n", m->vid, m->pid);
        }
    }
    /* Non-Realtek adapters */
    hci_transport_usb_add_device(0x0A12, 0x0001); /* CSR (Cambridge Silicon Radio) */
    hci_transport_usb_add_device(0x8087, 0x0029); /* Intel AX200/AX201 */
    hci_transport_usb_add_device(0x8087, 0x0032); /* Intel AX210 */

    if (!self->a760_firmware_.device_path().empty()) {
        ssc_winusb_select_a760(self->a760_firmware_.device_path().c_str(), [](void *context, void *device, void *usb, uint8_t pipe) -> int {
                auto *transport = static_cast<BtStackTransport *>(context);
                if (transport->a760_attempted_) return 0;
                transport->a760_attempted_ = true;
                try {
                    return initialize_a760_ram(device, usb, pipe, transport->a760_firmware_.payload(),
                                               transport->a760_report_) ? 1 : 0;
                } catch (...) {
                    return 0;
                } }, self);
    }

    /* Initialize HCI with WinUSB transport */
    hci_init(hci_transport_usb_instance(), nullptr);
    hci_set_hardware_error_callback([](uint8_t) {
        static btstack_context_callback_registration_t power_off{};
        static bool power_off_pending = false;
        if (std::exchange(power_off_pending, true)) return;
        power_off.callback = [](void *) {
            power_off_pending = false;
            hci_power_control(HCI_POWER_OFF);
        };
        btstack_run_loop_execute_on_main_thread(&power_off);
    });

    /* Realtek chipset initialization — only when a Realtek PID is configured.
     * set_product_id() must be called before init() with the detected PID.
     * For non-Realtek adapters (PID==0), skip chipset-specific init. */
    if (self->product_id_ != 0) {
        fprintf(stderr, "BTstack: Realtek adapter PID=0x%04X\n", self->product_id_);
        btstack_chipset_realtek_set_product_id(self->product_id_);

        /* Resolve firmware directory: explicit setting → exe dir fallback.
         * Stored in a member so the c_str() handed to BTstack survives
         * subsequent chipset_init() calls (hci_power_control_on() invokes
         * chipset_init again after hci_set_chipset). */
        self->resolved_fw_dir_.clear();
        if (!self->firmware_dir_.empty()) {
            self->resolved_fw_dir_ = self->firmware_dir_;
        } else {
            char exe_dir[MAX_PATH];
            if (GetModuleFileNameA(NULL, exe_dir, MAX_PATH)) {
                char *last_sep = strrchr(exe_dir, '\\');
                if (!last_sep) last_sep = strrchr(exe_dir, '/');
                if (last_sep) *last_sep = '\0';
                self->resolved_fw_dir_ = exe_dir;
            }
        }

        /* BTstack's chipset_init() unconditionally rebuilds firmware/config paths
         * as "${folder}/${patch_name}" when product_id is set, ignoring any
         * set_firmware_file_path() we call. patch_name has NO .bin extension
         * (e.g. "rtl8761bu_fw"), but our distribution and linux-firmware use
         * .bin. Use folder-based lookup and materialise no-extension aliases
         * (hard-link, falling back to copy) from the .bin files we ship. */
        const std::string &fw_dir = self->resolved_fw_dir_;
        if (!fw_dir.empty()) {
            btstack_chipset_realtek_set_firmware_folder_path(fw_dir.c_str());
            btstack_chipset_realtek_set_config_folder_path(fw_dir.c_str());
            fprintf(stderr, "BTstack: Firmware search path: %s\n", fw_dir.c_str());

            const char *fw_name = BtAdapterEnumerator::realtek_fw_name(self->product_id_);
            const char *cfg_name = BtAdapterEnumerator::realtek_cfg_name(self->product_id_);
            std::string fw_stem, cfg_stem;
            if (fw_name && cfg_name) {
                fw_stem = fw_name;
                cfg_stem = cfg_name;
            } else if (!self->fw_stem_.empty()) {
                fw_stem = self->fw_stem_ + "_fw";
                cfg_stem = self->fw_stem_ + "_config";
            }

            auto ensure_alias = [&fw_dir](const std::string &stem) {
                if (stem.empty()) return;
                std::string alias = fw_dir + "\\" + stem; /* no extension */
                std::string source = alias + ".bin";      /* shipped file */
                DWORD attrs = GetFileAttributesA(alias.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES) return; /* alias already exists */
                if (GetFileAttributesA(source.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    fprintf(stderr, "BTstack: WARNING firmware source missing: %s\n", source.c_str());
                    return;
                }
                if (CreateHardLinkA(alias.c_str(), source.c_str(), NULL)) {
                    fprintf(stderr, "BTstack: linked %s -> %s\n", stem.c_str(), source.c_str());
                } else if (CopyFileA(source.c_str(), alias.c_str(), TRUE)) {
                    fprintf(stderr, "BTstack: copied %s <- %s\n", alias.c_str(), source.c_str());
                } else {
                    fprintf(stderr, "BTstack: ERROR could not create alias %s (err=%lu)\n",
                            alias.c_str(), GetLastError());
                }
            };
            ensure_alias(fw_stem);
            ensure_alias(cfg_stem);
        }

        /* Register the Realtek chipset driver. This calls chipset_init()
         * immediately, which uses the product ID and folder path set above. */
        hci_set_chipset(btstack_chipset_realtek_instance());
    } else {
        fprintf(stderr, "BTstack: No Realtek PID configured, skipping chipset init\n");
    }

    fprintf(stderr, "BTstack: hci_init done, powering on...\n");
    fflush(stderr);

    /* Link key storage: file-backed if path was set, otherwise memory-only */
    if (!self->link_key_dir_.empty()) {
        btstack_link_key_db_file_set_path(self->link_key_dir_.c_str());
        hci_set_link_key_db(btstack_link_key_db_file_instance());
    } else {
        hci_set_link_key_db(btstack_link_key_db_memory_instance());
    }

    /* SSP: Just Works (no display, no keyboard) */
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_ssp_set_authentication_requirement(0); /* No MITM required */

    gap_set_local_name("SSC On Windows");

    /* Set device class: Audio (Major=0x04), Loudspeaker (Minor=0x14) — A2DP Source */
    gap_set_class_of_device(0x200414);

    /* Allow role switch — many headphones require being master */
    gap_set_allow_role_switch(true);

    ssc_hci_set_acl_accept_ready([]() -> int {
        auto *self = instance_;
        return self && auto_connect::accept_command_ready(self->page_in_flight_.load(),
                                                          self->standby_inquiry_active_.load() || self->inquiry_active_.load(),
                                                          self->scan_name_in_flight_.load());
    });
    gap_register_classic_connection_filter([](bd_addr_t address, hci_link_type_t type) -> int {
        auto &self = *instance_;
        std::lock_guard<std::mutex> guard(self.peer_mutex_);
        const bool same = self.has_remote_addr_ && memcmp(address, self.remote_addr_be_, 6) == 0;
        if (type != HCI_LINK_TYPE_ACL) return false;
        if ((self.outgoing_pending_ || self.a2dp_cid_.load()) && same)
            return !self.page_in_flight_.load();
        if (!self.accepts_standby_locked(address)) return false;
        link_key_t key{};
        link_key_type_t key_type{};
        const bool bonded = gap_get_link_key_for_bd_addr(address, key, &key_type);
        SecureZeroMemory(key, sizeof(key));
        return bonded;
    });
    /* Enable role switch and sniff mode in link policy */
    gap_set_default_link_policy_settings(0x0005);

    /* Extend page timeout to ~20 seconds (0x8000 * 0.625ms = 20.48s) */
    gap_set_page_timeout(0x8000);

    /* Initialize L2CAP — MUST be called before any profile init.
     * Registers L2CAP's event handler with HCI so L2CAP receives
     * Connection Complete events and can process channel state machines. */
    l2cap_init();

    /* Initialize SDP server (needed for remote devices querying our services) */
    sdp_init();
    rfcomm_init();

    /* Register HCI event handler (for BTSTACK_EVENT_STATE, pairing events, etc.) */
    hci_event_callback_registration.callback = &packet_handler_trampoline;
    hci_add_event_handler(&hci_event_callback_registration);

    /* Initialize A2DP Source */
    a2dp_source_init();
    a2dp_source_register_media_config_validator([](const avdtp_stream_endpoint_t *, const uint8_t *, uint16_t) -> uint8_t {
        // The application is the A2DP source. Even for an incoming signaling
        // connection it selects the codec and configures its matching encoder.
        return AVDTP_ERROR_CODE_BAD_STATE;
    });
    a2dp_source_register_packet_handler(&packet_handler_trampoline);

    /* Initialize AVRCP (volume control) */
    avrcp_init();
    avrcp_register_packet_handler(&packet_handler_trampoline);
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(&packet_handler_trampoline);
    ssc_avrcp_set_volume_rearm([](uint16_t cid) -> int {
        auto *self = instance_;
        if (!self || cid != self->avrcp_cid_.load() || !self->streaming_.load() ||
            !self->requested_vvt_profile_ || self->selected_codec_ != AudioCodec::LDAC) return 1;
        self->volume_rearm_at_ = GetTickCount64() + 150;
        return 0;
    });
    ssc_avrcp_set_volume_trace([](uint16_t cid, const char *event, uint8_t value) {
        auto *self = instance_;
        if (!self || self->avrcp_cid_.load() != cid) return;
        self->log_negotiation("AVRCP controller wire: CID=%u event=%s value=0x%02X\n", cid, event, value);
        if (strcmp(event, "register-tx-status") == 0 && value == ERROR_CODE_SUCCESS) {
            self->volume_register_deadline_ = GetTickCount64() + 2000;
            self->volume_register_on_wire_ = true;
        } else if (strcmp(event, "register-rx-interim") == 0 ||
                   (strcmp(event, "capability-volume-changed") == 0 && !value)) {
            self->volume_register_deadline_ = 0;
        }
    });
    avrcp_target_init();
    avrcp_target_register_packet_handler(&packet_handler_trampoline);

    /* Register vendor codec stream endpoints */
    self->register_codec_endpoints();

    const auto source_sdp = ssc_a2dp_register_source_sdp(self->a2dp_source_sdp_record_);
    self->log_negotiation("Local SDP Audio Source: UUID=0x110A PSM=0x0019 A2DP=0x0103 status=0x%02X\n", source_sdp);
    if (source_sdp != ERROR_CODE_SUCCESS) {
        self->signal_event(self->init_event_, false);
        return 0;
    }
    /* Enable custom pre-init so Realtek chipset driver can send
     * vendor commands before HCI Reset (Phase 1: read LMP subversion).
     * Without this, Phase 1 runs during Phase 2's slot and the
     * firmware download (Phase 2) never executes. */
    if (self->product_id_ != 0) {
        hci_enable_custom_pre_init();
    }

    /* Power on HCI — record start time to measure firmware loading */
    self->init_start_tick_ = GetTickCount();
    const int power_result = hci_power_control(HCI_POWER_ON);
    if (!self->a760_firmware_.device_path().empty()) {
        if (power_result) {
            self->a760_report_ += "BTstack HCI_POWER_ON failed (no USB fallback), code=" +
                                  std::to_string(power_result) + "\n";
            self->a760_init_failed_.store(true);
            return 0;
        } else {
            self->a760_power_started_.store(true);
        }
    }

    btstack_data_source_t media_source{};
    self->media_waitable_timer_ = CreateWaitableTimerExW(nullptr, nullptr,
                                                         CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                         TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (self->media_waitable_timer_) {
        btstack_run_loop_set_data_source_handle(&media_source, self->media_waitable_timer_);
        btstack_run_loop_set_data_source_handler(&media_source, [](btstack_data_source_t *, btstack_data_source_callback_type_t) {
            instance_->media_timer_pending_ = false;
            instance_->request_media_when_due();
        });
        btstack_run_loop_enable_data_source_callbacks(&media_source, DATA_SOURCE_CALLBACK_READ);
        btstack_run_loop_add_data_source(&media_source);
    }

    /* Run the event loop (blocks until shutdown) */
    btstack_timer_source_t buds_timer{};
    btstack_run_loop_set_timer_handler(&buds_timer, &buds_tick);
    btstack_run_loop_set_timer(&buds_timer, 100);
    btstack_run_loop_add_timer(&buds_timer);
    btstack_run_loop_execute();
    btstack_run_loop_remove_timer(&buds_timer);
    self->reset_media_playout();
    if (self->media_waitable_timer_) {
        btstack_run_loop_remove_data_source(&media_source);
        CloseHandle(self->media_waitable_timer_);
        self->media_waitable_timer_ = nullptr;
    }

    /* shutdown() owns the protocol and WinUSB objects after joining this thread. */
    fprintf(stderr, "BTstack: run loop exited, thread finishing\n");
    fflush(stderr);

    return 0;
}

void BtStackTransport::register_codec_endpoints() {
    /*
     * Register one AVDTP stream endpoint per codec.
     * Each endpoint has capabilities (what we support) and a default config.
     * BTstack matches these against remote device capabilities during connection.
     */

    ssc_avdtp_set_reject_observer([](uint16_t cid, uint8_t seid, uint8_t signal, uint8_t category, uint8_t error) {
        if (auto *self = instance_; self && cid == self->a2dp_cid_.load()) {
            self->log_negotiation("AVDTP reject payload: CID=%u SEID=%u signal=0x%02X category=0x%02X error=0x%02X\n",
                                  cid, seid, signal, category, error);
            if (error && seid == self->remote_seid_ && (signal == AVDTP_SI_SET_CONFIGURATION || signal == AVDTP_SI_OPEN)) {
                auto pending = connection_session::CodecResult::Pending;
                self->codec_result_.compare_exchange_strong(pending, connection_session::CodecResult::Rejected);
            }
        }
    });

    ssc_avdtp_set_config_observer([](uint16_t cid, const uint8_t *packet, uint16_t length) {
        auto *self = instance_;
        if (!self || cid != self->a2dp_cid_.load() || !length) return;
        const auto label = packet[0] >> 4;
        if (((packet[0] >> 2) & 3) <= 1) {
            self->configuration_sent_at_[label] = GetTickCount64();
            self->log_negotiation("AVDTP exchange TX SetConfiguration CID=%u transaction=%u\n", cid, label);
        }
        if (!diagnostic::tracing()) return;
        for (unsigned offset = 0; offset < length; offset += 32) {
            char bytes[32 * 3 + 1]{};
            for (unsigned i = 0; i < std::min<unsigned>(32, length - offset); ++i)
                snprintf(bytes + 3 * i, 4, "%02X ", packet[offset + i]);
            self->log_negotiation("AVDTP SetConfiguration TX CID=%u transaction=%u offset=%u: %s\n", cid, label, offset, bytes);
        }
    });
    ssc_avdtp_set_response_observer([](uint16_t cid, uint8_t signal, uint8_t transaction, uint8_t type,
                                       const uint8_t *packet, uint16_t length) {
        auto *self = instance_;
        if (!self || cid != self->a2dp_cid_.load() || transaction > 15 || type > 3) return;
        constexpr const char *types[]{"command", "general-reject", "accept", "reject"};
        const auto sent = signal == AVDTP_SI_SET_CONFIGURATION ? self->configuration_sent_at_[transaction] : 0;
        if (type == 2 && signal == AVDTP_SI_SET_CONFIGURATION) self->last_avdtp_success_.store("SetConfiguration accepted");
        if (type == 2 && signal == AVDTP_SI_OPEN) self->last_avdtp_success_.store("Open accepted");
        if (type == 2 && signal == AVDTP_SI_START) self->last_avdtp_success_.store("Start accepted");
        self->log_negotiation("AVDTP exchange RX CID=%u signal=0x%02X transaction=%u type=%s bytes=%u request_elapsed_ms=%lld\n",
                              cid, signal, transaction, types[type], length,
                              sent ? static_cast<long long>(GetTickCount64() - sent) : -1LL);
        if (!diagnostic::tracing()) return;
        for (unsigned offset = 0; offset < length; offset += 32) {
            char data[32 * 3 + 1]{};
            for (unsigned i = 0; i < std::min<unsigned>(32, length - offset); ++i)
                snprintf(data + 3 * i, 4, "%02X ", packet[offset + i]);
            self->log_negotiation("AVDTP response data offset=%u %s\n", offset, data);
        }
    });
    ssc_a2dp_set_sep_observer([](uint16_t cid, uint8_t seid, uint8_t type, uint8_t media, uint8_t busy) {
        auto &self = *instance_;
        if (cid != self.a2dp_cid_.load() || !seid || seid > 62) return;
        const auto mask = uint64_t{1} << seid;
        if (type == 0xff) {
            if (media == 1) self.remote_caps_.failed_seps |= mask;
            const char *status = media == 0 ? (busy ? "retry via GetAllCapabilities" : "retry via GetCapabilities") : media == 2 ? "response"
                                                                                                                  : media == 3   ? "second request"
                                                                                                                  : media == 4   ? "secondary request rejected; retain primary response"
                                                                                                                                 : "rejected by peer";
            self.log_negotiation("AVDTP capability query CID=%u SEID=%u %s detail=0x%02X\n", cid, seid, status, busy);
            return;
        }
        self.log_negotiation("AVDTP Discover CID=%u SEID=%u type=%u media=%u in_use=%u\n", cid, seid, type, media, busy);
        if (type != AVDTP_SINK || media != AVDTP_AUDIO) return;
        self.remote_caps_.audio_sink_seps |= mask;
        if (busy) self.remote_caps_.busy_seps |= mask;
    });

    // SBC, AAC, LDAC, Adaptive, SSC and LHDC plus the three aptX variants.
    static_assert(MAX_NR_AVDTP_STREAM_ENDPOINTS >= 6 + std::size(aptx::codecs));

    /* SBC endpoint — standard A2DP codec (mandatory) */
    {
        /*
         * SBC capability: 4 bytes
         * Byte 0: sampling_freq (44.1k=0x20, 48k=0x10) | channel_mode (joint_stereo=0x01, stereo=0x02, dual=0x04, mono=0x08)
         * Byte 1: block_length (16=0x10, 12=0x20, 8=0x40, 4=0x80) | subbands (8=0x04, 4=0x08) | alloc_method (loudness=0x01, SNR=0x02)
         * Byte 2: min_bitpool
         * Byte 3: max_bitpool
         */
        static uint8_t sbc_caps[4] = {0x3F, 0x15, 2, 53};   /* 44.1+48k, all ch modes, 16 blocks, 8 subbands, loudness */
        static uint8_t sbc_config[4] = {0x11, 0x15, 2, 53}; /* 48k, joint stereo */

        sbc_ep_ = a2dp_source_create_stream_endpoint(
            AVDTP_AUDIO, AVDTP_CODEC_SBC,
            sbc_caps, sizeof(sbc_caps),
            sbc_config, sizeof(sbc_config));
        if (sbc_ep_) {
            sbc_local_seid_ = avdtp_local_seid(sbc_ep_);
            fprintf(stderr, "BTstack: Registered SBC endpoint (SEID=%u)\n", sbc_local_seid_);
        }
    }

    /* AAC endpoint — MPEG-2/4 AAC-LC */
    {
        /*
         * AAC capability: 6 bytes per A2DP spec
         * Byte 0: LC object types (MPEG-2 = 0x80, MPEG-4 = 0x40)
         * Byte 1: high eight sampling bits (44.1 kHz = 0x01)
         * Byte 2: low four sampling bits (48 kHz = 0x80) | channels (mono = 0x08, stereo = 0x04)
         * Byte 3-5: bit_rate (VBR flag in byte 3 bit 7)
         */
        static uint8_t aac_caps[6] = {0xC0, 0x01, 0x8C, 0x03, 0xE8, 0x00};   /* AAC-LC, 44.1+48k, mono/stereo, 256kbps */
        static uint8_t aac_config[6] = {0x40, 0x00, 0x84, 0x03, 0xE8, 0x00}; /* AAC-LC, 48k, 2ch, 256kbps */

        aac_ep_ = a2dp_source_create_stream_endpoint(
            AVDTP_AUDIO, AVDTP_CODEC_MPEG_2_4_AAC,
            aac_caps, sizeof(aac_caps),
            aac_config, sizeof(aac_config));
        if (aac_ep_) {
            aac_local_seid_ = avdtp_local_seid(aac_ep_);
            fprintf(stderr, "BTstack: Registered AAC endpoint (SEID=%u)\n", aac_local_seid_);
        }
    }

    {
        static uint8_t caps[8] = {0x2d, 0x01, 0, 0, 0xaa, 0, ldac::rates, ldac::stereo};
        static uint8_t config[8]{};
        if (auto *endpoint = a2dp_source_create_stream_endpoint(
                AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP, caps, sizeof(caps), config, sizeof(config))) {
            ldac_local_seid_ = avdtp_local_seid(endpoint);
        } else {
            ldac_local_seid_ = 0;
        }
    }

    {
        if (AdaptiveEncoder::available() || AdaptiveEncoder::r1_available()) {
            static auto adaptive_caps = AdaptiveEncoder::r1_available() ? adaptive::source_capabilities : adaptive::capabilities;
            static std::array<uint8_t, adaptive::max_capability_size> adaptive_config{};
            const auto endpoint = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP,
                                                                     adaptive_caps.data(), adaptive_caps.size(), adaptive_config.data(), adaptive_config.size());
            adaptive_seid_ = endpoint ? avdtp_local_seid(endpoint) : 0;
        }
        static uint8_t aptx_caps[3][17]{}, aptx_config[3][17]{};
        for (unsigned i = 0; i < 3; ++i) {
            const auto &wire = aptx::codecs[i];
            write_vendor_codec_id(aptx_caps[i], wire.vendor, wire.codec);
            aptx_caps[i][6] = 0x32;
            auto *endpoint = a2dp_source_create_stream_endpoint(
                AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP, aptx_caps[i], wire.length,
                aptx_config[i], wire.kind == AudioCodec::AptxLl ? 17 : wire.length);
            aptx_seids_[i] = endpoint ? avdtp_local_seid(endpoint) : 0;
        }
    }

    /* SSC endpoint — Samsung vendor codec (0x75 / 0x0103) */
    {
        static uint8_t ssc_caps[7];
        static uint8_t ssc_config[7];
        write_vendor_codec_id(ssc_caps, SSC_VENDOR_ID, SSC_CODEC_ID);
        ssc_caps[6] = SSC_CAP_UHQ | codec_policy::SSC_RATE_44100 | codec_policy::SSC_RATE_48000;
        write_vendor_codec_id(ssc_config, SSC_VENDOR_ID, SSC_CODEC_ID);
        ssc_config[6] = SSC_CAP_BASIC; /* default config: 48k-class */

        ssc_ep_ = a2dp_source_create_stream_endpoint(
            AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP,
            ssc_caps, sizeof(ssc_caps),
            ssc_config, sizeof(ssc_config));
        if (ssc_ep_) {
            ssc_local_seid_ = avdtp_local_seid(ssc_ep_);
            fprintf(stderr, "BTstack: Registered SSC endpoint (SEID=%u)\n", ssc_local_seid_);
        }
    }
    {
        static auto capability = lhdc::capabilities;
        static decltype(capability) configuration{};
        auto *endpoint = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_NON_A2DP, capability.data(),
                                                            capability.size(), configuration.data(), configuration.size());
        if (endpoint) lhdc_local_seid_ = avdtp_local_seid(endpoint);
    }
}

/* ======================================================================== */
/* Shutdown                                                                 */
/* ======================================================================== */

void BtStackTransport::shutdown() {
    if (!running_.load()) return;

    RunLoopRequest power_off{};

    /* Power off HCI properly so the USB adapter is released.
     * Without this, the next launch can't open the adapter. */
    if (hci_ready_.load() || a760_power_started_.load()) {
        fprintf(stderr, "BTstack: powering off HCI...\n");
        fflush(stderr);

        /* Dispatch hci_power_control(HCI_POWER_OFF) to BTstack thread */
        power_off.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        if (power_off.done_event) {
            power_off.reg.callback = [](void *ctx) {
                auto *r = static_cast<RunLoopRequest *>(ctx);
                hci_power_control(HCI_POWER_OFF);
                SetEvent(r->done_event);
            };
            power_off.reg.context = &power_off;
            btstack_run_loop_execute_on_main_thread(&power_off.reg);
            WaitForSingleObject(power_off.done_event, 3000);
        }

        /* The same event also signals startup, so verify state after waking. */
        const auto timeout = GetTickCount64() + 5000;
        while (hci_ready_.load() && GetTickCount64() < timeout)
            WaitForSingleObject(init_event_, 100);
        fprintf(stderr, "BTstack: HCI powered off\n");
        fflush(stderr);
    }

    running_.store(false);
    streaming_.store(false);
    connected_.store(false);
    hci_ready_.store(false);

    /* Exit from a queued callback so an idle Windows run loop wakes up. */
    btstack_context_callback_registration_t exit_request{};
    exit_request.callback = [](void *) { btstack_run_loop_trigger_exit(); };
    if (WaitForSingleObject(thread_handle_, 0) == WAIT_TIMEOUT)
        btstack_run_loop_execute_on_main_thread(&exit_request);

    if (thread_handle_) {
        WaitForSingleObject(thread_handle_, INFINITE);
        CloseHandle(thread_handle_);
        thread_handle_ = nullptr;
        hci_close();
        hci_transport_usb_instance()->close();
        avrcp_target_deinit();
        avrcp_controller_deinit();
        avrcp_deinit();
        a2dp_source_deinit();
        rfcomm_deinit();
        sdp_client_deinit();
        sdp_unregister_service(sdp_get_service_record_handle(a2dp_source_sdp_record_));
        sdp_deinit();
        l2cap_deinit();
        btstack_run_loop_deinit();
        btstack_memory_deinit();
        if (!hci_dump_file_.empty()) hci_dump_windows_fs_close();
        hci_dump_init(nullptr);
    }

    if (power_off.done_event) CloseHandle(power_off.done_event);
    ssc_winusb_select_a760(nullptr, nullptr, nullptr);
    fprintf(stderr, "BTstack: shutdown complete\n");
    fflush(stderr);

    instance_ = nullptr;
}

/* ======================================================================== */
/* Connection                                                               */
/* ======================================================================== */

bool BtStackTransport::scan_devices(uint8_t duration_seconds) {
    if (!hci_ready_.load()) return false;

    /* duration is in units of 1.28 seconds */
    uint8_t duration_units = (uint8_t)((duration_seconds * 10 + 12) / 13); /* convert to 1.28s units */
    if (duration_units < 3) duration_units = 3;
    if (duration_units > 30) duration_units = 30;

    fprintf(stderr, "BTstack: Starting inquiry scan (~%u seconds)...\n",
            (unsigned)(duration_units * 128 / 100));
    fflush(stderr);
    ResetEvent(inquiry_event_);
    ResetEvent(cancel_event_);
    discovered_devices_.clear();
    inquiry_found_count_.store(0);
    inquiry_active_.store(true);

    /* Dispatch gap_inquiry_start to BTstack thread */
    RunLoopRequest req = {};
    req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    req.inquiry_duration = duration_units;
    req.reg.callback = [](void *ctx) {
        auto *r = static_cast<RunLoopRequest *>(ctx);
        bool receiving_acl;
        {
            std::lock_guard<std::mutex> guard(instance_->peer_mutex_);
            receiving_acl = instance_->standby_acl_requested_;
        }
        instance_->scan_cancel_sent_ = false;
        instance_->manual_inquiry_started_ = false;
        r->int_result = receiving_acl || instance_->scan_cancel_requested_.load()
                            ? ERROR_CODE_COMMAND_DISALLOWED
                            : gap_inquiry_start(r->inquiry_duration);
        SetEvent(r->done_event);
    };
    req.reg.context = &req;
    btstack_run_loop_execute_on_main_thread(&req.reg);
    WaitForSingleObject(req.done_event, 5000);
    CloseHandle(req.done_event);

    fprintf(stderr, "BTstack: gap_inquiry_start result=%d\n", req.int_result);
    fflush(stderr);
    if (req.int_result != 0) {
        fprintf(stderr, "BTstack: gap_inquiry_start failed (%d)\n", req.int_result);
        fflush(stderr);
        inquiry_active_.store(false);
        return false;
    }

    /* Wait for inquiry to complete */
    uint32_t timeout_ms = (duration_units * 1280) + 5000; /* inquiry time + margin */
    if (!wait_for_event(inquiry_event_, timeout_ms)) {
        fprintf(stderr, "BTstack: Inquiry timed out\n");
        /* Dispatch gap_inquiry_stop to BTstack thread */
        RunLoopRequest stop_req = {};
        stop_req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        stop_req.reg.callback = [](void *ctx) {
            auto *r = static_cast<RunLoopRequest *>(ctx);
            gap_inquiry_stop();
            SetEvent(r->done_event);
        };
        stop_req.reg.context = &stop_req;
        btstack_run_loop_execute_on_main_thread(&stop_req.reg);
        WaitForSingleObject(stop_req.done_event, 2000);
        CloseHandle(stop_req.done_event);
        inquiry_active_.store(false);
        return false;
    }

    fprintf(stderr, "BTstack: scan_devices returning, found %u device(s)\n",
            inquiry_found_count_.load());
    fflush(stderr);
    return inquiry_found_count_.load() > 0;
}

/* ======================================================================== */
/* Link key seeding / readback (5.6: persistent profile keys)                */
/* ======================================================================== */

bool BtStackTransport::seed_link_key(const uint8_t remote_addr[6],
                                     const std::string &key_hex, int type) {
    if (link_key_dir_.empty()) return false;
    if (key_hex.size() != 32) return false;

    link_key_t key;
    for (int i = 0; i < 16; i++) {
        unsigned int b = 0;
        char pair[3] = {key_hex[i * 2], key_hex[i * 2 + 1], '\0'};
        if (sscanf(pair, "%02x", &b) != 1) return false;
        key[i] = (uint8_t)b;
    }

    bd_addr_t addr;
    for (int i = 0; i < 6; i++) addr[i] = remote_addr[5 - i];

    btstack_link_key_db_file_instance()->put_link_key(addr, key, (link_key_type_t)type);
    fprintf(stderr, "BTstack: seeded link key for %02X:%02X:%02X:%02X:%02X:%02X\n",
            addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    return true;
}

bool BtStackTransport::get_link_key_hex(const uint8_t remote_addr[6],
                                        std::string &key_hex, int &type) {
    if (link_key_dir_.empty()) return false;

    bd_addr_t addr;
    for (int i = 0; i < 6; i++) addr[i] = remote_addr[5 - i];

    link_key_t key;
    link_key_type_t key_type;
    if (!btstack_link_key_db_file_instance()->get_link_key(addr, key, &key_type)) {
        return false;
    }

    char hex[33];
    for (int i = 0; i < 16; i++) sprintf(&hex[i * 2], "%02x", key[i]);
    hex[32] = '\0';
    key_hex = hex;
    type = (int)key_type;
    return true;
}

/* ======================================================================== */
/* Connect                                                                   */
/* ======================================================================== */

const BtStackTransport::StandbyPeer *BtStackTransport::standby_peer(const uint8_t *address) const {
    const auto found = std::find_if(standby_peers_.begin(), standby_peers_.end(), [address](const auto &peer) {
        return std::equal(peer.address.begin(), peer.address.end(), address);
    });
    return found == standby_peers_.end() ? nullptr : &*found;
}

bool BtStackTransport::accepts_standby_locked(const uint8_t *address) const {
    if (a2dp_cid_.load() || !standby_peer(address)) return false;
    const auto stage = security_stage_.load();
    if (!auto_connect::accepts_incoming(outgoing_pending_, automatic_page_,
                                        stage == connection_session::SecurityStage::OpenAcl || stage == connection_session::SecurityStage::WaitAcl))
        return false;
    return !((standby_acl_requested_ || standby_acl_ready_at_) &&
             memcmp(address, standby_acl_peer_.data(), 6) != 0);
}

std::optional<std::vector<std::string>> BtStackTransport::take_standby_observations() {
    std::lock_guard<std::mutex> guard(peer_mutex_);
    return std::exchange(completed_observations_, std::nullopt);
}

bool BtStackTransport::standby_outbound_blocked() {
    std::lock_guard<std::mutex> guard(peer_mutex_);
    return standby_inquiry_active_.load() || page_in_flight_.load() || scan_name_in_flight_.load() ||
           standby_acl_requested_ || standby_acl_ready_at_ || incoming_pending_;
}

bool BtStackTransport::wait_for_radio_idle() {
    const auto until = GetTickCount64() + 4500;
    const auto busy = [&] {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        return standby_inquiry_active_.load() || page_in_flight_.load() || scan_name_in_flight_.load() ||
               standby_acl_requested_;
    };
    while (busy() && GetTickCount64() < until) Sleep(20);
    if (busy()) {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        log_negotiation("Radio reservation deferred: inquiry=%d page=%d remote-name=%d incoming-acl=%d\n",
                        standby_inquiry_active_.load(), page_in_flight_.load(), scan_name_in_flight_.load(),
                        standby_acl_requested_);
        return false;
    }
    return true;
}

void BtStackTransport::drive_standby() {
    const auto now = GetTickCount64();
    bool can_probe;
    bool incoming;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        if (standby_acl_requested_ && now - standby_request_at_ >= CONNECT_TIMEOUT_MS)
            standby_acl_requested_ = false;
        incoming = standby_acl_requested_ || standby_acl_ready_at_ || incoming_pending_;
        can_probe = !standby_peers_.empty() && !incoming && !outgoing_pending_ && !a2dp_cid_.load();
    }
    if (standby_inquiry_active_.load()) {
        if ((!can_probe || radio_reserved_.load()) && standby_inquiry_started_ && !standby_inquiry_cancelled_ &&
            hci_can_send_command_packet_now() && gap_inquiry_stop() == ERROR_CODE_SUCCESS)
            standby_inquiry_cancelled_ = true;
        return;
    }
    if (!hci_ready_.load() || !standby_applied_ || !can_probe || radio_reserved_.load() ||
        inquiry_active_.load() || page_in_flight_.load() || scan_name_in_flight_.load() || !hci_can_send_command_packet_now()) return;
    if (!next_standby_inquiry_) next_standby_inquiry_ = now + 4000;
    if (now < next_standby_inquiry_) return;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        standby_observations_.clear();
    }
    standby_inquiry_start_ = now;
    standby_inquiry_cancelled_ = false;
    standby_inquiry_started_ = false;
    standby_inquiry_active_.store(true);
    const auto status = gap_inquiry_start(2);
    if (status) {
        standby_inquiry_active_.store(false);
        next_standby_inquiry_ = now + 5000;
    } else {
        next_standby_inquiry_ = now + 30000;
    }
    log_negotiation("Auto-connect standby inquiry: HCI status=0x%02X\n", status);
}

void BtStackTransport::set_incoming_peers(const std::vector<auto_connect::IncomingPeer> &peers) {
    std::lock_guard<std::mutex> guard(peer_mutex_);
    standby_peers_.clear();
    for (const auto &entry : peers) {
        StandbyPeer peer{};
        if (entry.address.size() != 17 || !sscanf_bd_addr(entry.address.c_str(), peer.address.data())) continue;
        peer.vvt_profile = entry.security_first;
        standby_peers_.push_back(peer);
    }
    if (!standby_peer(standby_acl_peer_.data())) {
        standby_acl_requested_ = false;
        standby_acl_ready_at_ = 0;
        standby_acl_handle_ = HCI_CON_HANDLE_INVALID;
    }
}

std::string BtStackTransport::pending_incoming_peer() {
    std::lock_guard<std::mutex> guard(peer_mutex_);
    if (standby_inquiry_active_.load() || page_in_flight_.load() || scan_name_in_flight_.load()) return {};
    const uint8_t *peer = nullptr;
    if (incoming_pending_ && a2dp_cid_.load() && standby_peer(remote_addr_be_))
        peer = remote_addr_be_;
    else if (!a2dp_cid_.load() && !outgoing_pending_ && standby_acl_ready_at_ &&
             GetTickCount64() >= standby_acl_ready_at_ && standby_peer(standby_acl_peer_.data()))
        peer = standby_acl_peer_.data();
    if (!peer) return {};

    // BTstack's formatter uses one shared buffer. This path runs on the UI
    // thread while the run loop can be formatting a different peer's MAC.
    char address[18];
    std::snprintf(address, sizeof(address), "%02X:%02X:%02X:%02X:%02X:%02X",
                  peer[0], peer[1], peer[2], peer[3], peer[4], peer[5]);
    return address;
}

bool BtStackTransport::connect_a2dp(const uint8_t remote_addr[6], bool authenticate_first,
                                    bool automatic, bool adaptive_reprobe, bool prefer_local_signaling) {
    using connection_session::SecurityStage;
    authenticate_before_profile_ = authenticate_first;
    if (!hci_ready_.load() || !wait_for_radio_idle() || WaitForSingleObject(cancel_event_, 0) == WAIT_OBJECT_0) return false;

    /* BTstack uses bd_addr_t as big-endian, but our addr is little-endian (Windows BTH_ADDR) */
    bd_addr_t addr;
    for (int i = 0; i < 6; i++) {
        addr[i] = remote_addr[5 - i];
    }

    // Close a previous session unless this worker can adopt the receiver's
    // signaling. Check again after disconnect in case the receiver won the race.
    {
        std::unique_lock<std::mutex> lock(peer_mutex_);
        const auto can_adopt = [&] {
            return !adaptive_reprobe && incoming_pending_ && a2dp_cid_.load() && memcmp(remote_addr_be_, addr, 6) == 0;
        };
        if (a2dp_cid_.load() && !can_adopt()) {
            // An authorized incoming peer can win the race after the UI tick.
            // Leave its pending connection for the next automatic selection.
            if (automatic && incoming_pending_) return false;
            lock.unlock();
            if (!disconnect()) return false;
            lock.lock();
        }
        if (can_adopt()) {
            const auto owned_cid = a2dp_cid_.load();
            incoming_pending_ = false;
            standby_acl_ready_at_ = 0;
            lock.unlock();
            log_negotiation("Session adopted receiver-initiated AVDTP signaling: handle=0x%04X CID=%u\n",
                            session_acl_handle_.load(), a2dp_cid_.load());
            const bool ready = connected_.load() || wait_for_event(connect_event_, CONNECT_TIMEOUT_MS);
            if (ready && a2dp_cid_.load() == owned_cid && connect_result_.load()) return true;
            disconnect(owned_cid);
            return false;
        }
        if (a2dp_cid_.load()) return false;
        if (automatic && (standby_acl_requested_ || standby_acl_ready_at_) &&
            memcmp(standby_acl_peer_.data(), addr, 6) != 0)
            return false;
        if (memcmp(standby_acl_peer_.data(), addr, 6) == 0) standby_acl_ready_at_ = 0;

        pnp_requested_.store(false);
        pnp_epoch_.fetch_add(1);
        pnp_result_.store(0);
        if (!has_remote_addr_ || memcmp(remote_addr_be_, addr, sizeof(addr)) != 0) {
            headset_control_.store(0);
            aap_pro_family_.store(false);
            buds_did_retry_ = false;
        }
        {
            std::lock_guard<std::mutex> guard(remote_name_mutex_);
            remote_name_.reset();
            remote_name_attempts_ = 0;
            remote_name_retry_at_ = 0;
        }

        remote_caps_ = {};
        session_acl_handle_.store(HCI_CON_HANDLE_INVALID);
        disconnect_reason_.store(0);
        signaling_released_at_.store(0);
        disconnect_occurred_.store(false);
        ResetEvent(static_cast<HANDLE>(connect_event_));
        connect_result_.store(false);
        signaling_failure_.store(0);
        preflight_failure_.store(nullptr);
        ResetEvent(static_cast<HANDLE>(stream_event_));
        stream_result_.store(false);

        memcpy(remote_addr_be_, addr, 6);
        has_remote_addr_ = true;
        incoming_pending_ = false;
        outgoing_pending_ = true;
        automatic_page_ = automatic;
        requested_vvt_profile_ = authenticate_first;
        last_avdtp_success_.store("none");
        connection_tick_ = GetTickCount64();
        adaptive_reprobe_ = adaptive_reprobe;
        prefer_local_signaling_ = prefer_local_signaling;
    }
    log_negotiation("Session outgoing A2DP request: peer=%02X:%02X:%02X:%02X:%02X:%02X security-first=%d tick=%llu\n",
                    addr[0], addr[1], addr[2], addr[3], addr[4], addr[5], authenticate_first,
                    static_cast<unsigned long long>(connection_tick_.load()));

    {
        /* Configure the page timeout before creating the ACL on the run loop. */
        RunLoopRequest req = {};
        req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        memcpy(req.addr, addr, 6);
        req.automatic = automatic;
        req.reg.callback = [](void *ctx) {
            auto *r = static_cast<RunLoopRequest *>(ctx);
            if (r->automatic) {
                link_key_t key{};
                link_key_type_t type{};
                const bool bonded = gap_get_link_key_for_bd_addr(r->addr, key, &type);
                SecureZeroMemory(key, sizeof(key));
                if (!bonded) {
                    r->u8_result = ERROR_CODE_PIN_OR_KEY_MISSING;
                    SetEvent(r->done_event);
                    return;
                }
            }
            gap_set_page_timeout(r->automatic ? 0x1800 : 0x8000);
            instance_->page_cancel_sent_ = false;
            instance_->security_stage_.store(connection_session::SecurityStage::OpenAcl);
            SetEvent(r->done_event);
        };
        req.reg.context = &req;
        btstack_run_loop_execute_on_main_thread(&req.reg);
        WaitForSingleObject(req.done_event, 5000);
        CloseHandle(req.done_event);

        if (req.u8_result != ERROR_CODE_SUCCESS) {
            std::lock_guard<std::mutex> guard(peer_mutex_);
            outgoing_pending_ = false;
            log_negotiation("A2DP establish request failed: status=0x%02X\n", req.u8_result);
            return false;
        }
    }
    /* Wait for stream establishment (includes signaling connection + SEP discovery) */
    if (!wait_for_event(connect_event_, CONNECT_TIMEOUT_MS)) {
        const auto stage = security_stage_.exchange(SecurityStage::Idle);
        if (stage == SecurityStage::WaitAcl && page_in_flight_.load()) page_release_requested_.store(true);
        {
            std::lock_guard<std::mutex> guard(peer_mutex_);
            outgoing_pending_ = false;
        }
        if (authenticate_first && stage != SecurityStage::Idle && stage != SecurityStage::Profile) {
            preflight_failure_.store(stage == SecurityStage::WaitSecurity ? "GAP authentication/encryption timeout" : "HCI ACL timeout");
            signaling_failure_.store(ERROR_CODE_CONNECTION_TIMEOUT);
        }
        log_negotiation("Connection timed out or cancelled: security-first=%d phase=%u last_success=%s elapsed=%llu ms\n",
                        authenticate_first, static_cast<unsigned>(stage), last_avdtp_success_.load(),
                        static_cast<unsigned long long>(GetTickCount64() - connection_tick_.load()));
        disconnect();
        return false;
    }

    security_stage_.store(SecurityStage::Idle);
    if (connect_result_.load()) return true;
    disconnect();
    return false;
}

// Called by the BTstack run loop. Use the same BR/EDR ACL for GAP security
// and AVDTP. Dedicated bonding would drop any saved key and end the link.
void BtStackTransport::drive_profile_connection() {
    using connection_session::SecurityStage;
    if (page_in_flight_.load() && page_release_requested_.load() && !page_cancel_sent_ &&
        hci_can_send_command_packet_now())
        page_cancel_sent_ = hci_send_cmd(&hci_create_connection_cancel, page_peer_.data()) == ERROR_CODE_SUCCESS;
    auto stage = security_stage_.load();
    if ((stage != SecurityStage::OpenAcl && stage != SecurityStage::WaitAcl && stage != SecurityStage::StartProfile && stage != SecurityStage::WaitPeerProfile) ||
        WaitForSingleObject(cancel_event_, 0) == WAIT_OBJECT_0) return;
    bd_addr_t peer;
    bool preempt;
    bool wait_for_peer;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        if (!outgoing_pending_) return;
        memcpy(peer, remote_addr_be_, sizeof(peer));
        if (!automatic_page_ && stage == SecurityStage::OpenAcl && standby_acl_requested_) return;
        preempt = automatic_page_ && (standby_acl_requested_ || standby_acl_ready_at_) &&
                  memcmp(peer, standby_acl_peer_.data(), 6) != 0;
        wait_for_peer = requested_vvt_profile_ && !adaptive_reprobe_ && !prefer_local_signaling_;
    }
    if (preempt && stage == SecurityStage::OpenAcl) {
        fail_profile_connection("automatic page yielded to bonded incoming request", ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION);
        return;
    }
    if (stage == SecurityStage::WaitAcl) {
        if (preempt && !page_cancel_sent_ && hci_can_send_command_packet_now()) {
            page_release_requested_.store(true);
            if (page_in_flight_.load())
                page_cancel_sent_ = hci_send_cmd(&hci_create_connection_cancel, page_peer_.data()) == ERROR_CODE_SUCCESS;
            log_negotiation("Auto-connect page preemption: cancel sent=%d\n", page_cancel_sent_);
        }
        // Wait for the terminal Connection Complete before another page.
        return;
    }
    auto *acl = hci_connection_for_bd_addr_and_type(peer, BD_ADDR_TYPE_ACL);
    if (stage == SecurityStage::StartProfile || stage == SecurityStage::WaitPeerProfile) {
        if (!acl || acl->state != OPEN ||
            !connection_session::authenticated_acl(security_handle_, acl->con_handle,
                                                   gap_security_level(acl->con_handle), gap_get_security_level(), 0)) {
            fail_profile_connection("secured ACL released before AVDTP", ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER);
            return;
        }
        if (stage == SecurityStage::StartProfile) {
            peer_profile_wait_started_ = GetTickCount64();
            if (security_stage_.compare_exchange_strong(stage, SecurityStage::WaitPeerProfile))
                log_negotiation("Secure ACL ready: AVDTP role=%s\n", wait_for_peer ? "peer-first" : "local-first");
            return;
        }
        if (wait_for_peer && !connection_session::peer_profile_wait_elapsed(GetTickCount64() - peer_profile_wait_started_)) return;
        // An incoming L2CAP channel can still be configuring when the wait expires.
        if (avdtp_get_connection_for_bd_addr(peer)) return;
        if (!security_stage_.compare_exchange_strong(stage, SecurityStage::Profile)) return;
        uint16_t cid = 0;
        const auto status = a2dp_source_establish_stream(peer, &cid);
        log_negotiation("Secured AVDTP dispatch: ACL=0x%04X CID=%u status=0x%02X; SDP Audio Sink then signaling\n",
                        security_handle_, cid, status);
        if (status != ERROR_CODE_SUCCESS)
            fail_profile_connection("AVDTP dispatch", status);
        else if (cid)
            a2dp_cid_.store(cid);
        return;
    }

    if (acl && acl->state == OPEN) {
        security_handle_ = acl->con_handle;
        const auto required = gap_get_security_level();
        const auto current = gap_security_level(security_handle_);
        log_negotiation("ACL security before profile: handle=0x%04X achieved=%u required=%u\n",
                        security_handle_, current, required);
        if (connection_session::authenticated_acl(security_handle_, security_handle_, current, required, 0)) {
            security_stage_.compare_exchange_strong(stage, SecurityStage::StartProfile);
        } else if (security_stage_.compare_exchange_strong(stage, SecurityStage::WaitSecurity)) {
            gap_request_security_level(security_handle_, required);
        }
        return;
    }
    if (!acl && !hci_can_send_command_packet_now()) return;
    link_key_t key{};
    link_key_type_t key_type{};
    const bool saved = gap_get_link_key_for_bd_addr(peer, key, &key_type);
    SecureZeroMemory(key, sizeof(key));
    log_negotiation("ACL before profile: peer=%s reused-pending=%d saved-bond=%d key-type=%d\n",
                    bd_addr_to_str(peer), acl != nullptr, saved, saved ? static_cast<int>(key_type) : -1);
    if (!security_stage_.compare_exchange_strong(stage, SecurityStage::WaitAcl)) return;
    if (!acl) {
        std::copy_n(peer, 6, page_peer_.begin());
        page_release_requested_.store(false);
        page_in_flight_.store(true);
        const auto result = hci_send_cmd(&hci_create_connection, peer, hci_usable_acl_packet_types(), 0, 0, 0, hci_get_allow_role_switch());
        if (result != ERROR_CODE_SUCCESS && result != ERROR_CODE_ACL_CONNECTION_ALREADY_EXISTS &&
            security_stage_.load() == SecurityStage::WaitAcl) {
            page_in_flight_.store(false);
            fail_profile_connection("HCI Create Connection", result);
        }
    }
}

void BtStackTransport::fail_profile_connection(const char *stage, uint8_t status) {
    if (security_stage_.exchange(connection_session::SecurityStage::Idle) == connection_session::SecurityStage::Idle) return;
    {
        std::lock_guard<std::mutex> guard(peer_mutex_);
        outgoing_pending_ = false;
    }
    preflight_failure_.store(stage);
    signaling_failure_.store(status);
    connect_result_.store(false);
    log_negotiation("Security-first connection failed: stage=%s status=0x%02X elapsed=%llu ms\n", stage,
                    status, static_cast<unsigned long long>(GetTickCount64() - connection_tick_.load()));
    signal_event(connect_event_, false);
}

void BtStackTransport::log_audio_diagnostic(const std::string &message) {
    log_negotiation("%s\n", message.c_str());
}

uint32_t BtStackTransport::compatible_capture_rate(AudioCodec codec, uint32_t preferred) const {
    if (codec == AudioCodec::LDAC) {
        for (auto rate : {preferred ? preferred : 48000u, preferred ? preferred : 44100u,
                          preferred ? preferred : 96000u, preferred ? preferred : 88200u}) {
            for (const auto &sep : remote_caps_.ldac_seps)
                if ((sep.frequencies & ldac::rate_bit(rate)) && (sep.modes & ldac::stereo)) return rate;
        }
        return 0;
    }
    if (codec == AudioCodec::LhdcV5) {
        for (const auto rate : {48000u, 44100u}) {
            if (preferred && rate != preferred) continue;
            for (const auto &sep : remote_caps_.lhdc_v5_seps)
                if (lhdc_local_seid_ && (sep.rates & lhdc::rate_bit(rate))) return rate;
        }
        return 0;
    }
    if (codec == AudioCodec::AptxAdaptive)
        return adaptive_seid_ && !remote_caps_.adaptive_seps.empty() && (!preferred || preferred == adaptive::rate)
                   ? adaptive::rate
                   : 0;
    if (aptx::supported(codec) || codec == AudioCodec::SbcXq) {
        for (uint32_t rate : {preferred ? preferred : 48000u, preferred ? preferred : 44100u}) {
            if (codec == AudioCodec::SbcXq) {
                for (const auto &sep : remote_caps_.sbc_seps)
                    if (audio_codec_config::sbc_xq_bitpool(sep, rate)) return rate;
            } else {
                for (const auto &sep : remote_caps_.aptx_seps)
                    if (sep.wire.kind == codec && (sep.rates & aptx::rate_bit(rate))) return rate;
            }
        }
        return 0;
    }
    if (preferred && preferred != 44100 && preferred != 48000) return 0;
    for (auto rate : {preferred ? preferred : 48000u, preferred ? preferred : 44100u}) {
        if (codec == AudioCodec::AAC) {
            for (const auto &sep : remote_caps_.aac_seps)
                if (audio_codec_config::aac_object(sep, rate, 2) || audio_codec_config::aac_object(sep, rate, 1))
                    return rate;
        } else if (codec == AudioCodec::SBC) {
            for (const auto &sep : remote_caps_.sbc_seps)
                if (audio_codec_config::sbc_mode(sep, rate, 2) || audio_codec_config::sbc_mode(sep, rate, 1))
                    return rate;
        }
    }
    return 0;
}

bool BtStackTransport::configure_codec(AudioCodec codec, uint32_t sample_rate, uint8_t channels, EncoderQuality quality, Ssc48Mode ssc_48_mode) {
    using connection_session::CodecResult;
    codec_result_.store(CodecResult::Unavailable);
    const auto cid = a2dp_cid_.load();
    if (!cid || !connected_.load()) return false;

    /* Clear stale stream event from any previous attempt */
    ResetEvent(static_cast<HANDLE>(stream_event_));
    stream_result_.store(false);

    negotiated_rate_.store(0);
    requested_ssc_config_ = 0;
    ssc_48_mode_ = ssc_48_mode;
    selected_codec_ = codec;
    sample_rate_ = sample_rate;
    channels_ = channels;
    quality_ = quality;

    /* Determine local and remote SEIDs based on codec */
    uint8_t local = 0, remote = 0;
    uint8_t sbc_minimum = 2;
    uint8_t aac_object = 0;
    const aptx::Endpoint *aptx_endpoint = nullptr;
    const lhdc::Endpoint *lhdc_endpoint = nullptr;
    switch (codec) {
    case AudioCodec::LhdcV5:
        if (channels != 2) return false;
        for (const auto &sep : remote_caps_.lhdc_v5_seps) {
            if (!(sep.rates & lhdc::rate_bit(sample_rate))) continue;
            lhdc_endpoint = &sep;
            remote = sep.seid;
            local = lhdc_local_seid_;
            break;
        }
        break;
    case AudioCodec::AptxAdaptive:
        if (channels != 2 || sample_rate != adaptive::rate || !adaptive_seid_ || remote_caps_.adaptive_seps.empty()) return false;
        local = adaptive_seid_;
        remote = remote_caps_.adaptive_seps.front().seid;
        break;
    case AudioCodec::Aptx:
    case AudioCodec::AptxHd:
    case AudioCodec::AptxLl:
        if (channels != 2) return false;
        for (unsigned i = 0; i < 3; ++i)
            if (aptx::codecs[i].kind == codec) local = aptx_seids_[i];
        for (const auto &sep : remote_caps_.aptx_seps) {
            if (sep.wire.kind != codec || !(sep.rates & aptx::rate_bit(sample_rate))) continue;
            aptx_endpoint = &sep;
            remote = sep.seid;
            break;
        }
        break;
    case AudioCodec::SbcXq:
        if (channels != 2) return false;
        local = sbc_local_seid_;
        for (const auto &sep : remote_caps_.sbc_seps) {
            const auto bitpool = audio_codec_config::sbc_xq_bitpool(sep, sample_rate);
            if (!bitpool) continue;
            remote = sep.seid;
            sbc_minimum = sep.minimum;
            sbc_bitpool_ = bitpool;
            sbc_mode_ = AVDTP_CHANNEL_MODE_DUAL_CHANNEL;
            break;
        }
        break;
    case AudioCodec::LDAC:
        if (channels != 2) return false;
        local = ldac_local_seid_;
        for (const auto &sep : remote_caps_.ldac_seps) {
            if (!(sep.frequencies & ldac::rate_bit(sample_rate)) || !(sep.modes & ldac::stereo)) continue;
            remote = sep.seid;
            break;
        }
        break;
    case AudioCodec::SBC:
        if (!remote_caps_.sbc) return false;
        local = sbc_local_seid_;
        for (const auto &sep : remote_caps_.sbc_seps) {
            const auto mode = audio_codec_config::sbc_mode(sep, sample_rate, channels);
            if (!mode) continue;
            remote = sep.seid;
            sbc_mode_ = mode;
            sbc_minimum = sep.minimum;
            sbc_bitpool_ = audio_codec_config::sbc_bitpool(sep,
                                                           quality == EncoderQuality::High ? 53 : quality == EncoderQuality::Standard ? 35
                                                                                                                                      : 19);
            break;
        }
        break;
    case AudioCodec::AAC:
        if (!remote_caps_.aac) return false;
        local = aac_local_seid_;
        for (const auto &sep : remote_caps_.aac_seps) {
            aac_object = audio_codec_config::aac_object(sep, sample_rate, channels);
            if (!aac_object) continue;
            remote = sep.seid;
            aac_mpeg2_ = aac_object == 1;
            aac_bitrate_ = audio_codec_config::aac_bitrate(sep,
                                                           quality == EncoderQuality::High ? 256000 : quality == EncoderQuality::Standard ? 192000
                                                                                                                                          : 128000);
            break;
        }
        break;
    case AudioCodec::SSC:
        if (!remote_caps_.ssc) return false;
        local = ssc_local_seid_;
        {
            const auto &seps = remote_caps_.ssc_seps;
            const auto selected = codec_policy::select_ssc_endpoint(seps.data(), seps.size(), sample_rate, ssc_48_mode);
            remote = selected.seid;
            requested_ssc_config_ = selected.configuration;
            if (!remote)
                log_negotiation("SSC: no advertised SEP for rate=%u Hz mode=%u\n", sample_rate, static_cast<unsigned>(ssc_48_mode));
        }
        break;
    }

    if (local == 0 || remote == 0) {
        log_negotiation("BTstack: no compatible SEP codec=%u rate=%u channels=%u\n",
                        static_cast<unsigned>(codec), sample_rate, static_cast<unsigned>(channels));
        return false;
    }
    local_seid_ = local;
    remote_seid_ = remote;

    /* Build codec configuration for SET_CONFIGURATION */
    uint8_t config_info[adaptive::max_capability_size];
    uint8_t config_len = 0;

    switch (codec) {
    case AudioCodec::LhdcV5:
        if (!lhdc_endpoint) return false;
        lhdc_config_ = lhdc::configuration(*lhdc_endpoint, sample_rate);
        config_len = static_cast<uint8_t>(lhdc_config_.size());
        std::copy(lhdc_config_.begin(), lhdc_config_.end(), config_info);
        log_negotiation("LHDC V5 SetConfiguration: SEID=%u rate=%u depth=%u P7=0x%02X\n",
                        remote, sample_rate, lhdc_config_[7] & 2 ? 24 : 16, lhdc_config_[7]);
        break;
    case AudioCodec::AptxAdaptive:
        config_len = adaptive::configuration(remote_caps_.adaptive_seps.front(), adaptive_configuration_);
        if (!config_len) return false;
        adaptive_configuration_length_ = config_len;
        memcpy(config_info, adaptive_configuration_.data(), config_len);
        log_negotiation("AVDTP aptX Adaptive SET_CONFIGURATION: %s local=%u remote=%u length=%u 48000Hz/24bit mode=0x%02X\n",
                        adaptive_r1() ? "R1" : "R2", local, remote, config_len, adaptive_configuration_[7]);
        break;
    case AudioCodec::Aptx:
    case AudioCodec::AptxHd:
    case AudioCodec::AptxLl:
        if (!aptx_endpoint) return false;
        memset(config_info, 0, sizeof(config_info));
        write_vendor_codec_id(config_info, aptx_endpoint->wire.vendor, aptx_endpoint->wire.codec);
        config_info[6] = aptx::rate_bit(sample_rate) | 2;
        config_len = aptx_endpoint->wire.length;
        if (codec == AudioCodec::AptxLl) {
            aptx::ll_configuration(*aptx_endpoint, config_info + 7);
            log_negotiation("aptX LL SET_CONFIGURATION: SEID=%u vendor=0x%08X rate=%u flags=0x%02X bytes=%u target=%u initial=%u SRA=%u/%u good=%u; raw stereo, no backchannel\n",
                            remote, aptx_endpoint->wire.vendor, sample_rate, config_info[7], config_len,
                            little_endian_read_16(config_info, 9), little_endian_read_16(config_info, 11), config_info[13],
                            config_info[14], little_endian_read_16(config_info, 15));
        }
        break;
    case AudioCodec::LDAC:
        write_vendor_codec_id(config_info, ldac::vendor, ldac::codec);
        config_info[6] = ldac::rate_bit(sample_rate);
        config_info[7] = ldac::stereo;
        config_len = 8;
        log_negotiation("LDAC SET_CONFIGURATION: SEID=%u rate=%u stereo\n", remote, sample_rate);
        break;
    case AudioCodec::SSC: {
        write_vendor_codec_id(config_info, SSC_VENDOR_ID, SSC_CODEC_ID);
        config_info[6] = requested_ssc_config_;
        log_negotiation("BTstack: SSC SET_CONFIGURATION: SEID=%u remote cap=0x%02X rate=%u config=0x%02X\n",
                        static_cast<unsigned>(remote), static_cast<unsigned>(remote_caps_.ssc_cap), sample_rate,
                        static_cast<unsigned>(config_info[6]));
        if (config_info[6] == 0) return false;
        config_len = 7;
        break;
    }
    case AudioCodec::SbcXq:
    case AudioCodec::SBC:
    case AudioCodec::AAC:
        /* SBC and AAC use typed config structs, handled below */
        config_len = 0;
        break;
    }

    /* Dispatch codec configuration to BTstack thread */
    RunLoopRequest req = {};
    req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    req.config_a2dp_cid = cid;
    req.config_local_seid = local;
    req.config_remote_seid = remote;
    req.config_codec = codec;
    memcpy(req.config_info, config_info, config_len);
    req.config_info_len = config_len;

    /* Prepare SBC/AAC typed config structs */
    if (codec == AudioCodec::SBC || codec == AudioCodec::SbcXq) {
        memset(&req.sbc_config, 0, sizeof(req.sbc_config));
        req.sbc_config.sampling_frequency = static_cast<uint16_t>(sample_rate);
        req.sbc_config.channel_mode = static_cast<avdtp_channel_mode_t>(sbc_mode_);
        req.sbc_config.block_length = AVDTP_SBC_BLOCK_LENGTH_16;
        req.sbc_config.subbands = AVDTP_SBC_SUBBANDS_8;
        req.sbc_config.allocation_method = AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS;
        req.sbc_config.min_bitpool_value = sbc_minimum;
        req.sbc_config.max_bitpool_value = sbc_bitpool_;
        log_negotiation("AVDTP SBC local=%u remote=%u rate=%u mode=%u blocks=16 subbands=8 loudness bitpool=%u..%u\n",
                        local, remote, sample_rate, sbc_mode_, sbc_minimum, sbc_bitpool_);
    } else if (codec == AudioCodec::AAC) {
        memset(&req.aac_config, 0, sizeof(req.aac_config));
        req.aac_config.object_type = aac_mpeg2_ ? AVDTP_AAC_MPEG2_LC : AVDTP_AAC_MPEG4_LC;
        req.aac_config.sampling_frequency = sample_rate;
        req.aac_config.channels = channels;
        req.aac_config.bit_rate = aac_bitrate_;
        req.aac_config.vbr = 0;
        req.aac_config.drc = false;
        log_negotiation("AVDTP AAC local=%u remote=%u object=%u rate=%u channels=%u bitrate=%u VBR=0\n",
                        local, remote, aac_object, sample_rate, channels, aac_bitrate_);
    }

    req.reg.callback = [](void *ctx) {
        auto *r = static_cast<RunLoopRequest *>(ctx);
        auto &self = *instance_;
        if (r->config_a2dp_cid != self.a2dp_cid_.load() || !self.connected_.load()) {
            r->u8_result = ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER;
            SetEvent(r->done_event);
            return;
        }
        switch (r->config_codec) {
        case AudioCodec::SbcXq:
        case AudioCodec::SBC:
            r->u8_result = a2dp_source_set_config_sbc(
                r->config_a2dp_cid, r->config_local_seid, r->config_remote_seid,
                &r->sbc_config);
            break;
        case AudioCodec::AAC:
            r->u8_result = a2dp_source_set_config_mpeg_aac(
                r->config_a2dp_cid, r->config_local_seid, r->config_remote_seid,
                &r->aac_config);
            break;
        default:
            if (r->config_codec == AudioCodec::AptxAdaptive) {
                auto *endpoint = avdtp_get_stream_endpoint_for_seid(r->config_local_seid);
                if (!endpoint) {
                    r->u8_result = ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER;
                    break;
                }
                // BTstack asserts exact length when the remote accepts the configuration.
                endpoint->media_codec_configuration_len = r->config_info_len;
            }
            r->u8_result = a2dp_source_set_config_other(
                r->config_a2dp_cid, r->config_local_seid, r->config_remote_seid,
                r->config_codec == AudioCodec::AptxAdaptive ? instance_->adaptive_configuration_.data() : r->config_codec == AudioCodec::LhdcV5 ? instance_->lhdc_config_.data()
                                                                                                                                                : r->config_info,
                r->config_info_len);
            break;
        }
        SetEvent(r->done_event);
    };
    codec_result_.store(CodecResult::Pending);
    req.reg.context = &req;
    btstack_run_loop_execute_on_main_thread(&req.reg);
    WaitForSingleObject(req.done_event, 5000);
    CloseHandle(req.done_event);

    uint8_t status = req.u8_result;
    if (status != ERROR_CODE_SUCCESS) {
        auto pending = CodecResult::Pending;
        codec_result_.compare_exchange_strong(pending, status == ERROR_CODE_COMMAND_DISALLOWED ? CodecResult::Busy : status == ERROR_CODE_UNKNOWN_CONNECTION_IDENTIFIER ? CodecResult::Released
                                                                                                                                                                        : CodecResult::DispatchFailed);
        log_negotiation("AVDTP SET_CONFIGURATION dispatch failed (0x%02X) local=%u remote=%u\n", status, local, remote);
        return false;
    }

    /* Wait for stream established event */
    if (!wait_for_event(stream_event_, STREAM_TIMEOUT_MS)) {
        auto pending = CodecResult::Pending;
        codec_result_.compare_exchange_strong(pending, CodecResult::TimedOut);
        log_negotiation("BTstack: Stream configuration wait ended: CID=%u outcome=%u timeout=%u ms last_success=%s\n",
                        cid, static_cast<unsigned>(codec_result()), STREAM_TIMEOUT_MS, last_avdtp_success_.load());
        return false;
    }

    return stream_result_.load();
}

uint16_t BtStackTransport::signaling_cid_for(const uint8_t address[6]) {
    std::lock_guard<std::mutex> guard(peer_mutex_);
    return std::equal(address, address + 6, std::reverse_iterator(remote_addr_be_ + 6)) ? a2dp_cid_.load() : 0;
}

bool BtStackTransport::disconnect(uint16_t expected_cid) {
    const auto cid = a2dp_cid_.load();
    if (!cid || (expected_cid && expected_cid != cid)) return true;

    streaming_.store(false);
    log_negotiation("AVDTP disconnect requested: CID=%u tick=%llu\n", a2dp_cid_.load(), static_cast<unsigned long long>(GetTickCount64()));

    /* Dispatch a2dp_source_disconnect to BTstack thread */
    ResetEvent(static_cast<HANDLE>(disconnect_event_));
    RunLoopRequest req = {};
    req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    req.config_a2dp_cid = cid;
    req.reg.callback = [](void *ctx) {
        auto *r = static_cast<RunLoopRequest *>(ctx);
        if (instance_->a2dp_cid_.load() == r->config_a2dp_cid) {
            instance_->local_disconnect_cid_.store(r->config_a2dp_cid);
            a2dp_source_disconnect(r->config_a2dp_cid);
        }
        SetEvent(r->done_event);
    };
    req.reg.context = &req;
    btstack_run_loop_execute_on_main_thread(&req.reg);
    WaitForSingleObject(req.done_event, 5000);
    CloseHandle(req.done_event);

    return a2dp_cid_.load() != cid ||
           WaitForSingleObject(disconnect_event_, DISCONNECT_TIMEOUT_MS) == WAIT_OBJECT_0;
}

bool BtStackTransport::retire_media_acl(uint16_t handle, const uint8_t address[6]) {
    struct Request {
        btstack_context_callback_registration_t callback{};
        std::array<uint8_t, 6> peer{};
        uint16_t handle;
    };
    auto *request = new Request{};
    std::reverse_copy(address, address + 6, request->peer.begin());
    request->handle = handle;
    retiring_acl_.store(handle);
    request->callback.context = request;
    request->callback.callback = [](void *ctx) {
        std::unique_ptr<Request> req(static_cast<Request *>(ctx));
        auto &self = *instance_;
        const auto *link = hci_connection_for_handle(req->handle);
        if (!link || !std::equal(req->peer.begin(), req->peer.end(), link->address)) {
            // The original ACL is already gone. A reused handle belongs to another peer.
            self.retiring_acl_.store(HCI_CON_HANDLE_INVALID);
            return;
        }
        const auto result = gap_disconnect(req->handle);
        self.log_negotiation("ACL stall disconnect: handle=0x%04X status=0x%02X\n", req->handle, result);
    };
    btstack_run_loop_execute_on_main_thread(&request->callback);
    const auto deadline = GetTickCount64() + 3000;
    while (retiring_acl_.load() == handle && GetTickCount64() < deadline &&
           WaitForSingleObject(cancel_event_, 20) == WAIT_TIMEOUT) {}
    return retiring_acl_.exchange(HCI_CON_HANDLE_INVALID) == HCI_CON_HANDLE_INVALID;
}

bool BtStackTransport::check_disconnected() {
    if (!disconnect_occurred_.load()) return false;
    const auto released = signaling_released_at_.load();
    // The L2CAP release can be dispatched before the HCI reason.
    if (released && !disconnect_reason_.load() && GetTickCount64() - released < 300) return false;
    return disconnect_occurred_.exchange(false);
}

void BtStackTransport::begin_connection_attempt() {
    ResetEvent(cancel_event_);
}

void BtStackTransport::cancel_pending_waits() {
    SetEvent(static_cast<HANDLE>(cancel_event_));
}

bool BtStackTransport::reconnect(bool start_media) {
    if (!hci_ready_.load() || !has_remote_addr_) {
        fprintf(stderr, "BTstack: Cannot reconnect — HCI not ready or no stored address\n");
        return false;
    }

    uint8_t address[6];
    std::reverse_copy(remote_addr_be_, remote_addr_be_ + sizeof(remote_addr_be_), address);
    const auto previous_r1 = adaptive_r1();
    const auto previous_lhdc_pcm = lhdc_pcm_config();
    if (!connect_a2dp(address, authenticate_before_profile_)) return false;

    /* Re-configure codec with same settings */
    if (!configure_codec(selected_codec_, sample_rate_, channels_, quality_, ssc_48_mode_)) {
        fprintf(stderr, "BTstack: Reconnect codec config failed\n");
        disconnect();
        return false;
    }

    if ((selected_codec_ == AudioCodec::AptxAdaptive && adaptive_r1() != previous_r1) ||
        (selected_codec_ == AudioCodec::LhdcV5 && lhdc_pcm_config() != previous_lhdc_pcm)) {
        log_negotiation("Reconnect selected different codec parameters; restart the encoder with a new session\n");
        disconnect();
        return false;
    }
    if (!start_media) return true;

    /* Re-start stream */
    if (!start_stream()) {
        fprintf(stderr, "BTstack: Reconnect stream start failed\n");
        disconnect();
        return false;
    }

    fprintf(stderr, "BTstack: Reconnected and streaming\n");
    return true;
}

/* ======================================================================== */
/* Streaming                                                                */
/* ======================================================================== */

bool BtStackTransport::start_stream() {
    if (!connected_.load() || local_seid_ == 0) return false;

    /* Clear stale start event from any previous attempt */
    ResetEvent(static_cast<HANDLE>(start_event_));
    start_result_.store(false);
    first_media_tick_.store(0);
    first_media_sent_.store(false);

    /* Dispatch a2dp_source_start_stream to BTstack thread */
    RunLoopRequest req = {};
    req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    req.start_a2dp_cid = a2dp_cid_;
    req.start_local_seid = local_seid_;
    req.reg.callback = [](void *ctx) {
        auto *r = static_cast<RunLoopRequest *>(ctx);
        r->u8_result = a2dp_source_start_stream(r->start_a2dp_cid, r->start_local_seid);
        SetEvent(r->done_event);
    };
    req.reg.context = &req;
    btstack_run_loop_execute_on_main_thread(&req.reg);
    WaitForSingleObject(req.done_event, 5000);
    CloseHandle(req.done_event);

    if (req.u8_result != ERROR_CODE_SUCCESS) {
        log_negotiation("AVDTP START dispatch failed status=0x%02X\n", req.u8_result);
        return false;
    }

    if (!wait_for_event(start_event_, STREAM_TIMEOUT_MS)) {
        log_negotiation("AVDTP START wait ended timeout=%u ms\n", STREAM_TIMEOUT_MS);
        return false;
    }

    return start_result_.load();
}

bool BtStackTransport::stop_stream() {
    if (!streaming_.load()) return true;

    /* Dispatch a2dp_source_pause_stream to BTstack thread */
    RunLoopRequest req = {};
    req.done_event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    req.start_a2dp_cid = a2dp_cid_;
    req.start_local_seid = local_seid_;
    req.reg.callback = [](void *ctx) {
        auto *r = static_cast<RunLoopRequest *>(ctx);
        a2dp_source_pause_stream(r->start_a2dp_cid, r->start_local_seid);
        SetEvent(r->done_event);
    };
    req.reg.context = &req;
    btstack_run_loop_execute_on_main_thread(&req.reg);
    WaitForSingleObject(req.done_event, 5000);
    CloseHandle(req.done_event);

    streaming_.store(false);
    return true;
}

bool BtStackTransport::remote_sep_busy(uint8_t seid) const {
    return seid <= 62 && (remote_caps_.busy_seps & (uint64_t{1} << seid));
}

void BtStackTransport::reset_media_playout() {
    media_sequence_ = 0;
    lhdc_sequence_ = 0;
    aac_partial_unit_ = false;
    if (media_timer_pending_) {
        if (media_waitable_timer_) CancelWaitableTimer(media_waitable_timer_);
        btstack_run_loop_remove_timer(static_cast<btstack_timer_source_t *>(media_timer_));
        media_timer_pending_ = false;
    }
    media_can_send_pending_ = false;
    media_clock_ = {};
    playout_stalls_.store(0);
    applied_playout_ms_.store(0);
    acl_credit_waits_.store(0);
    link_send_errors_.store(0);
    sent_rtp_bytes_.store(0);
    sent_payload_bytes_.store(0);
    sent_packets_.store(0);
    sent_samples_.store(0);
    media_host_waits_.store(0);
    media_credit_retries_.store(0);
    media_acl_completed_.store(0);
    std::lock_guard<std::mutex> lock(send_mutex_);
    media_expired_packets_.store(0);
    media_queue_ms_.store(0);
    media_peak_depth_.store(0);
    media_queue_count_.store(0);
    media_queue_head_ = media_queue_tail_ = 0;
    media_last_enqueue_us_ = 0;
    last_paced_send_us_ = 0;
    last_paced_samples_ = 0;
    last_session_acl_completion_us_ = 0;
    acl_stall_ = {};
    stalled_acl_.store(HCI_CON_HANDLE_INVALID);
    media_queue_full_.store(0);
    media_acl_free_.store(-1);
    lost_media_samples_.store(0);
    ssc_winusb_take_acl_stats();
}

BtStackTransport::MediaStats BtStackTransport::media_stats() const {
    return {lost_media_samples_.load(), media_acl_free_.load(), sent_payload_bytes_.load(), sent_packets_.load(), media_expired_packets_.load() + media_queue_full_.load(),
            media_credit_retries_.load(), media_acl_completed_.load(), sent_samples_.load(), media_host_waits_.load(), media_queue_ms_.load(), media_peak_depth_.load()};
}

void BtStackTransport::update_media_queue_stats() {
    const auto count = static_cast<uint32_t>(media_queue_count_.load());
    const auto last = (media_queue_head_ + MEDIA_QUEUE_CAPACITY - 1) % MEDIA_QUEUE_CAPACITY;
    const auto &newest = media_queue_[last];
    media_queue_ms_.store(count ? audio_timing::queue_span_ms(newest.timestamp + newest.samples,
                                                              media_queue_[media_queue_tail_].timestamp, sample_rate_)
                                : 0);
    if (count > media_peak_depth_.load()) media_peak_depth_.store(count);
}

uint32_t BtStackTransport::target_media_buffer() const {
    // LL receivers have a small decode buffer. Leave up to 20 ms on the
    // host, including capture batching, and report this applied limit to UI.
    return selected_codec_ == AudioCodec::AptxLl ? std::min(playout_buffer(), 20u) : playout_buffer();
}

static uint64_t media_now_us() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

void BtStackTransport::pop_media_packet() {
    media_queue_tail_ = (media_queue_tail_ + 1) % MEDIA_QUEUE_CAPACITY;
    media_queue_count_.fetch_sub(1);
}

void BtStackTransport::discard_expired_media(uint64_t now_us) {
    // Raw aptX has no RTP timestamp for a dropped unit and carries a
    // continuous predictive stream. Let a transient pause drain in order.
    if (aptx::raw(selected_codec_) || aac_partial_unit_) return;
    unsigned expired = 0;
    while (media_queue_count_.load() &&
           audio_timing::media_packet_expired(now_us, media_queue_[media_queue_tail_].queued_at, target_media_buffer())) {
        const auto &packet = media_queue_[media_queue_tail_];
        if (selected_codec_ != AudioCodec::AAC || packet.marker) lost_media_samples_.fetch_add(packet.samples);
        pop_media_packet();
        ++expired;
    }
    if (expired) {
        media_expired_packets_.fetch_add(expired);
        update_media_queue_stats();
    }
}

void BtStackTransport::schedule_media_timer(uint64_t delay_us) {
    if (media_waitable_timer_) {
        LARGE_INTEGER interval{};
        interval.QuadPart = -static_cast<int64_t>(delay_us) * 10;
        if (SetWaitableTimer(media_waitable_timer_, &interval, 0, nullptr, nullptr, FALSE)) {
            media_timer_pending_ = true;
            return;
        }
    }
    auto *timer = static_cast<btstack_timer_source_t *>(media_timer_);
    btstack_run_loop_set_timer_context(timer, this);
    btstack_run_loop_set_timer_handler(timer, [](btstack_timer_source_t *source) {
        auto *self = static_cast<BtStackTransport *>(btstack_run_loop_get_timer_context(source));
        self->media_timer_pending_ = false;
        self->request_media_when_due();
    });
    btstack_run_loop_set_timer(timer, static_cast<uint32_t>((delay_us + 999) / 1000));
    media_timer_pending_ = true;
    btstack_run_loop_add_timer(timer);
}

void BtStackTransport::request_media_when_due() {
    if (!streaming_.load() || !a2dp_cid_ || !sample_rate_ ||
        media_timer_pending_ || media_can_send_pending_) return;
    uint32_t timestamp;
    uint64_t enqueued;
    bool new_segment;
    {
        std::lock_guard<std::mutex> lock(send_mutex_);
        discard_expired_media(media_now_us());
        if (!media_queue_count_.load()) return;
        auto &head = media_queue_[media_queue_tail_];
        timestamp = head.timestamp;
        enqueued = head.queued_at;
        new_segment = std::exchange(head.new_segment, false);
    }
    const auto now = media_now_us();
    auto due = media_clock_.due(timestamp, sample_rate_, enqueued, now, target_media_buffer(), new_segment);
    if (selected_codec_ == AudioCodec::AptxLl && last_paced_send_us_)
        due = std::max(due, last_paced_send_us_ + audio_timing::ll_min_spacing_us(last_paced_samples_, sample_rate_));
    else if (selected_codec_ == AudioCodec::LDAC && requested_vvt_profile_)
        due = audio_timing::vvt_ldac_deadline(due, last_paced_send_us_, last_paced_samples_, sample_rate_);
    playout_stalls_.store(media_clock_.stalls());
    applied_playout_ms_.store(media_clock_.applied_buffer(), std::memory_order_relaxed);
    if (due > now) {
        schedule_media_timer(due - now);
        return;
    }
    if (const auto *link = hci_connection_for_bd_addr_and_type(remote_addr_be_, BD_ADDR_TYPE_ACL)) {
        if (hci_number_free_acl_slots_for_handle(link->con_handle) == 0)
            acl_credit_waits_.fetch_add(1, std::memory_order_relaxed);
        else if (!hci_can_send_acl_packet_now(link->con_handle))
            media_host_waits_.fetch_add(1, std::memory_order_relaxed);
    }
    media_can_send_pending_ = true;
    media_can_send_requested_at_ = GetTickCount64();
    a2dp_source_stream_endpoint_request_can_send_now(a2dp_cid_, local_seid_);
}

bool BtStackTransport::send_media(const uint8_t *data, uint32_t size,
                                  uint32_t timestamp, uint32_t samples, uint8_t frames,
                                  AudioCodec codec) {
    if (!streaming_.load()) return false;

    /* Enqueue under lock — keep critical section minimal so the BTstack
     * thread (CAN_SEND_NOW handler) isn't blocked during L2CAP writes. */
    {
        std::lock_guard<std::mutex> lock(send_mutex_);

        if (!streaming_.load()) return false;
        const auto buffer_size = static_cast<uint32_t>(sizeof(MediaPacket::data));
        const auto mtu = static_cast<uint32_t>(get_media_mtu());
        const auto limit = std::min(buffer_size, mtu ? mtu : 679u);
        const bool aac = codec == AudioCodec::AAC;
        const bool frame_count_header = codec == AudioCodec::SBC || codec == AudioCodec::SbcXq || codec == AudioCodec::LDAC;
        const bool lhdc_v5 = codec == AudioCodec::LhdcV5;
        const unsigned header_bytes = lhdc_v5 ? lhdc::payload_header : static_cast<unsigned>(frame_count_header);
        const auto count = aac ? audio_codec_config::aac_fragment_count(size, limit) : 1u;
        if (count > static_cast<uint32_t>(MEDIA_QUEUE_CAPACITY - media_queue_count_.load())) {
            media_queue_full_.fetch_add(count);
            lost_media_samples_.fetch_add(samples);
            return true; // accounted here; producer must not retry this timestamp
        }
        if (!size || !samples || !count ||
            (aac && frames != 1) ||
            (frame_count_header && (frames < 1 || frames > 15)) ||
            (lhdc_v5 && (frames < 1 || frames > 63)) ||
            (!aac && (header_bytes > limit || size > limit - header_bytes))) {
            send_failure_count_.fetch_add(1);
            lost_media_samples_.fetch_add(samples);
            return false;
        }

        // A LATM access unit may span multiple RTP packets with the same
        // timestamp. Reserve space for all fragments before enqueueing any.
        const auto queued_at = media_now_us();
        const bool new_segment = !media_queue_count_.load() && media_last_enqueue_us_ &&
                                 queued_at - media_last_enqueue_us_ >=
                                     (codec == AudioCodec::AptxLl ? 50000u : 250000u);
        media_last_enqueue_us_ = queued_at;
        for (uint32_t fragment = 0; fragment < count; ++fragment) {
            MediaPacket &slot = media_queue_[media_queue_head_];
            const auto offset = aac ? fragment * limit : 0u;
            const auto bytes = std::min(limit, size - offset);
            if (frame_count_header) slot.data[0] = frames;
            if (lhdc_v5) {
                slot.data[0] = lhdc::packet_flags(frames);
                slot.data[1] = lhdc_sequence_++;
            }
            memcpy(slot.data + header_bytes, data + offset, bytes);
            slot.size = bytes + header_bytes;
            slot.timestamp = timestamp;
            slot.marker = aac && fragment + 1 == count;
            slot.samples = samples;
            slot.new_segment = new_segment && fragment == 0;
            slot.queued_at = queued_at;
            media_queue_head_ = (media_queue_head_ + 1) % MEDIA_QUEUE_CAPACITY;
        }
        media_queue_count_.fetch_add(static_cast<int>(count));
        update_media_queue_stats();
    }
    /* --- send_mutex released --- */

    /* Trigger CAN_SEND_NOW on the BTstack thread (lock-free).
     * Only queue one request at a time to avoid corrupting the linked list. */
    if (!media_trigger_pending_.exchange(true)) {
        auto *reg = static_cast<btstack_context_callback_registration_t *>(media_trigger_reg_);
        reg->callback = [](void *ctx) {
            auto *self = static_cast<BtStackTransport *>(ctx);
            self->media_trigger_pending_.store(false);
            self->request_media_when_due();
        };
        reg->context = this;
        btstack_run_loop_execute_on_main_thread(reg);
    }

    return true;
}

uint16_t BtStackTransport::get_media_mtu() const {
    /* media_mtu_ is cached by STREAM_ESTABLISHED handler on the BTstack thread */
    return media_mtu_;
}

bool BtStackTransport::is_connected() const {
    return connected_.load();
}

bool BtStackTransport::is_streaming() const {
    return streaming_.load();
}

uint32_t BtStackTransport::get_and_reset_send_failure_count() {
    return send_failure_count_.exchange(0);
}

uint32_t BtStackTransport::get_queue_depth() const {
    int count = media_queue_count_.load();
    return (count > 0) ? static_cast<uint32_t>(count) : 0;
}

AudioCodec BtStackTransport::get_selected_codec() const {
    return selected_codec_;
}

/* ======================================================================== */
/* Event Handling                                                           */
/* ======================================================================== */

void BtStackTransport::packet_handler_trampoline(uint8_t packet_type, uint16_t channel,
                                                 uint8_t *packet, uint16_t size) {
    if (instance_) {
        instance_->handle_packet(packet_type, channel, packet, size);
    }
}

void BtStackTransport::handle_packet(uint8_t packet_type, uint16_t channel,
                                     uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;

    if (packet_type == HCI_EVENT_PACKET) {
        uint8_t event_type = hci_event_packet_get_type(packet);
        if (diagnostic::tracing() && (event_type == HCI_EVENT_CONNECTION_COMPLETE ||
                                      event_type == HCI_EVENT_DISCONNECTION_COMPLETE || event_type == HCI_EVENT_AUTHENTICATION_COMPLETE ||
                                      event_type == HCI_EVENT_ENCRYPTION_CHANGE || event_type == HCI_EVENT_COMMAND_STATUS))
            log_negotiation("HCI event code=0x%02X length=%u (see decoded fields below)\n", event_type, size);
        if (event_type == HCI_EVENT_AUTHENTICATION_COMPLETE && size >= 5) {
            log_negotiation("HCI authentication complete: handle=0x%04X status=0x%02X\n",
                            little_endian_read_16(packet, 3), packet[2]);
        }
        if (event_type == HCI_EVENT_COMMAND_STATUS && size >= 6) {
            const auto opcode = hci_event_command_status_get_command_opcode(packet);
            const auto status = hci_event_command_status_get_status(packet);
            if (opcode == HCI_OPCODE_HCI_INQUIRY && inquiry_active_.load())
                manual_inquiry_started_ = status == ERROR_CODE_SUCCESS;
            if (opcode == HCI_OPCODE_HCI_INQUIRY && standby_inquiry_active_.load()) {
                standby_inquiry_started_ = status == ERROR_CODE_SUCCESS;
                if (status) log_negotiation("Standby HCI Inquiry command status: 0x%02X\n", status);
            }
            if (opcode == HCI_OPCODE_HCI_ACCEPT_CONNECTION_REQUEST && status) {
                std::lock_guard<std::mutex> guard(peer_mutex_);
                standby_acl_requested_ = false;
                log_negotiation("HCI Accept Connection Request command status: 0x%02X\n", status);
            }
            if (opcode == HCI_OPCODE_HCI_REMOTE_NAME_REQUEST && status) {
                if (scan_name_in_flight_.exchange(false)) {
                    scan_name_deadline_ = 0;
                    signal_event(inquiry_event_, true);
                } else {
                    std::lock_guard<std::mutex> guard(remote_name_mutex_);
                    remote_name_request_ = {};
                }
            }
            if (opcode == HCI_OPCODE_HCI_CREATE_CONNECTION && status &&
                (security_stage_.load() == connection_session::SecurityStage::WaitAcl || page_in_flight_.load())) {
                page_in_flight_.store(false);
                page_release_requested_.store(false);
                fail_profile_connection(status == ERROR_CODE_COMMAND_DISALLOWED
                                            ? "HCI Create Connection command disallowed (not a page timeout)"
                                            : "HCI Create Connection command status",
                                        status);
            }
        }
        if (size >= 13 && event_type == HCI_EVENT_COMMAND_COMPLETE &&
            little_endian_read_16(packet, 3) == HCI_OPCODE_HCI_READ_BUFFER_SIZE && !packet[5]) {
            controller_acl_buffers_ = little_endian_read_16(packet, 9);
            log_negotiation("HCI buffer size: %u ACL credits, max payload %u bytes\n",
                            controller_acl_buffers_, little_endian_read_16(packet, 6));
        }

        if (!a760_firmware_.device_path().empty() && !init_result_.load() && !a760_init_failed_.load() &&
            event_type == HCI_EVENT_COMMAND_COMPLETE && size >= 5 &&
            little_endian_read_16(packet, 3) == 0x1001) {
            a760_post_reset_verified_ = size == 14 && packet[5] == 0 &&
                                        packet[6] == 0x0a && packet[9] == 0x0a &&
                                        little_endian_read_16(packet, 10) == 0x005d &&
                                        little_endian_read_16(packet, 7) == (a760::patch_version >> 16) &&
                                        little_endian_read_16(packet, 12) == (a760::patch_version & 0xffff);
            char trace[192];
            if (size == 14) {
                snprintf(trace, sizeof(trace),
                         "BTstack HCI 0x1001 after reset: status=0x%02X HCI=0x%02X rev=0x%04X LMP=0x%02X subver=0x%04X manufacturer=0x%04X\n",
                         static_cast<unsigned>(packet[5]), static_cast<unsigned>(packet[6]),
                         static_cast<unsigned>(little_endian_read_16(packet, 7)),
                         static_cast<unsigned>(packet[9]), static_cast<unsigned>(little_endian_read_16(packet, 12)),
                         static_cast<unsigned>(little_endian_read_16(packet, 10)));
            } else {
                snprintf(trace, sizeof(trace), "BTstack HCI 0x1001 after reset: unexpected length %u\n",
                         static_cast<unsigned>(size));
            }
            a760_report_ += trace;
            if (!a760_post_reset_verified_) a760_init_failed_.store(true);
        }

        switch (event_type) {
        case BTSTACK_EVENT_STATE: {
            uint8_t state = btstack_event_state_get_state(packet);
            if (state == HCI_STATE_WORKING) {
                if (!a760_firmware_.device_path().empty() && !a760_post_reset_verified_) {
                    a760_report_ += "ABORT: BTstack did not confirm patched HCI version after reset\n";
                    a760_init_failed_.store(true);
                    break;
                }
                if (!a760_firmware_.device_path().empty() && !init_result_.load())
                    a760_report_ += "BTstack HCI_STATE_WORKING; discovery available\n";
                uint32_t elapsed = GetTickCount() - init_start_tick_;
                fprintf(stderr, "BTstack: HCI ready (took %lu ms)\n", (unsigned long)elapsed);
                if (elapsed < 500) {
                    fprintf(stderr, "BTstack: WARNING — HCI init < 500ms, "
                                    "Realtek firmware likely NOT loaded\n");
                } else {
                    fprintf(stderr, "BTstack: Firmware loading appears successful "
                                    "(>500ms init time)\n");
                }
                fflush(stderr);
                bd_addr_t controller;
                gap_local_bd_addr(controller);
                log_negotiation("Controller route=BTstack USB/WinUSB PID=0x%04X address=%s build=%s\n",
                                product_id_, bd_addr_to_str(controller), SSC_SOURCE_REVISION);
                hci_ready_.store(true);
                init_result_.store(true);
                signal_event(init_event_, true);
            } else if (state == HCI_STATE_OFF) {
                fprintf(stderr, "BTstack: HCI state OFF\n");
                fflush(stderr);
                hci_ready_.store(false);
                /* Signal init_event_ so shutdown() can proceed */
                SetEvent(init_event_);
            }
            break;
        }

        case HCI_EVENT_USER_CONFIRMATION_REQUEST:
            /* Auto-accept pairing (Just Works) */
            {
                bd_addr_t addr;
                hci_event_user_confirmation_request_get_bd_addr(packet, addr);
                fprintf(stderr, "BTstack: Auto-accepting pairing with %02X:%02X:%02X:%02X:%02X:%02X\n",
                        addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
                gap_ssp_confirmation_response(addr);
            }
            break;

        case HCI_EVENT_PIN_CODE_REQUEST:
            /* Legacy pairing: respond with default PIN "0000" */
            {
                bd_addr_t addr;
                hci_event_pin_code_request_get_bd_addr(packet, addr);
                gap_pin_code_response(addr, "0000");
            }
            break;

        case HCI_EVENT_NUMBER_OF_COMPLETED_PACKETS: {
            if (size < 3 || packet[2] > (size - 3) / 4 || !streaming_.load()) break;
            const auto handle = session_acl_handle_.load();
            for (unsigned i = 0; i < packet[2]; ++i) {
                if ((little_endian_read_16(packet, 3 + 4 * i) & 0x0fff) != handle) continue;
                const auto count = little_endian_read_16(packet, 5 + 4 * i);
                if (!count) continue;
                media_acl_completed_.fetch_add(count);
                if (acl_stall_.waiting && acl_stall_.previous_completed + count == media_acl_completed_.load() &&
                    media_now_us() - last_session_acl_completion_us_ >= 100000)
                    log_negotiation("ACL returned: handle=0x%04X count=%u free=%d\n",
                                    handle, count, hci_number_free_acl_slots_for_handle(handle));
                last_session_acl_completion_us_ = media_now_us();
            }
            break;
        }

        case HCI_EVENT_MODE_CHANGE:
            if (size >= 8 && hci_event_mode_change_get_status(packet) == 0 &&
                hci_event_mode_change_get_handle(packet) == session_acl_handle_.load()) {
                link_mode_ = hci_event_mode_change_get_mode(packet);
                log_negotiation("HCI ACL mode=%u interval=%u slots\n", link_mode_, hci_event_mode_change_get_interval(packet));
                if (streaming_.load() && link_mode_ == 2 &&
                    (selected_codec_ == AudioCodec::LDAC || selected_codec_ == AudioCodec::AptxLl))
                    log_negotiation("Exit Sniff Mode requested: result=0x%02X\n", gap_sniff_mode_exit(session_acl_handle_.load()));
            }
            break;

        case HCI_EVENT_MAX_SLOTS_CHANGED:
            if (size >= 5 && hci_event_max_slots_changed_get_handle(packet) == session_acl_handle_.load())
                log_negotiation("HCI ACL max_slots=%u\n", hci_event_max_slots_changed_get_lmp_max_slots(packet));
            break;

        case HCI_EVENT_HARDWARE_ERROR: {
            const auto usb = ssc_winusb_take_acl_stats();
            log_negotiation("HCI hardware error: code=0x%02X WinUSB ACL write errors=%u/%u last_error=%u\n",
                            size >= 3 ? packet[2] : 0, usb.submit_failures, usb.completion_failures, usb.last_error);
            break;
        }

        case HCI_EVENT_AUTHENTICATION_COMPLETE_EVENT:
            log_negotiation("HCI authentication complete: handle=0x%04X status=0x%02X\n",
                            hci_event_authentication_complete_get_connection_handle(packet),
                            hci_event_authentication_complete_get_status(packet));
            break;
        case HCI_EVENT_ENCRYPTION_CHANGE:
            log_negotiation("HCI encryption change: handle=0x%04X status=0x%02X enabled=%u\n",
                            hci_event_encryption_change_get_connection_handle(packet),
                            hci_event_encryption_change_get_status(packet), hci_event_encryption_change_get_encryption_enabled(packet));
            break;
        case HCI_EVENT_ENCRYPTION_CHANGE_V2:
            log_negotiation("HCI encryption change v2: handle=0x%04X status=0x%02X enabled=%u key-size=%u\n",
                            hci_event_encryption_change_v2_get_connection_handle(packet),
                            hci_event_encryption_change_v2_get_status(packet),
                            hci_event_encryption_change_v2_get_encryption_enabled(packet),
                            hci_event_encryption_change_v2_get_encryption_key_size(packet));
            break;
        case HCI_EVENT_IO_CAPABILITY_REQUEST:
            log_negotiation("HCI SSP IO capability request\n");
            break;
        case HCI_EVENT_IO_CAPABILITY_RESPONSE:
            log_negotiation("HCI SSP remote IO=%u auth-requirement=0x%02X\n",
                            hci_event_io_capability_response_get_io_capability(packet),
                            hci_event_io_capability_response_get_authentication_requirements(packet));
            break;
        case GAP_EVENT_PAIRING_COMPLETE:
            log_negotiation("GAP pairing complete: handle=0x%04X status=0x%02X\n",
                            gap_event_pairing_complete_get_con_handle(packet), gap_event_pairing_complete_get_status(packet));
            break;
        case HCI_EVENT_SIMPLE_PAIRING_COMPLETE:
            log_negotiation("HCI SSP complete: status=0x%02X\n", hci_event_simple_pairing_complete_get_status(packet));
            break;
        case HCI_EVENT_CONNECTION_REQUEST: {
            bd_addr_t peer;
            hci_event_connection_request_get_bd_addr(packet, peer);
            const auto type = hci_event_connection_request_get_link_type(packet);
            if (type == 1) {
                std::lock_guard<std::mutex> guard(peer_mutex_);
                const bool allowed = standby_peer(peer) != nullptr;
                const bool admissible = accepts_standby_locked(peer);
                log_negotiation("Incoming ACL: peer=%s allowed=%d admissible=%d reservation=%d ready=%d\n",
                                bd_addr_to_str(peer), allowed, admissible, standby_acl_requested_,
                                standby_acl_ready_at_ != 0);
                if (!standby_acl_requested_ && !standby_acl_ready_at_ && accepts_standby_locked(peer) &&
                    (!outgoing_pending_ || memcmp(peer, remote_addr_be_, 6) != 0)) {
                    link_key_t key{};
                    link_key_type_t key_type{};
                    standby_acl_requested_ = gap_get_link_key_for_bd_addr(peer, key, &key_type);
                    SecureZeroMemory(key, sizeof(key));
                    if (standby_acl_requested_) {
                        std::copy_n(peer, 6, standby_acl_peer_.begin());
                        standby_request_at_ = GetTickCount64();
                        log_negotiation("Auto-connect incoming ACL reserved: peer=%s\n", bd_addr_to_str(peer));
                    } else {
                        log_negotiation("Incoming ACL has no saved bond: peer=%s\n", bd_addr_to_str(peer));
                    }
                }
            }
            log_negotiation("HCI incoming connection request: link type=%u\n", type);
            break;
        }
        case HCI_EVENT_LINK_KEY_REQUEST: {
            bd_addr_t peer;
            hci_event_link_key_request_get_bd_addr(packet, peer);
            link_key_t key;
            link_key_type_t type;
            const bool saved = gap_get_link_key_for_bd_addr(peer, key, &type);
            SecureZeroMemory(key, sizeof(key));
            log_negotiation("HCI link key request: peer=%s saved=%d key-type=%d\n",
                            bd_addr_to_str(peer), saved, saved ? static_cast<int>(type) : -1);
            break;
        }
        case HCI_EVENT_LINK_KEY_NOTIFICATION:
            if (size >= 25) log_negotiation("HCI link key notification: key-type=%u\n", packet[24]);
            break;
        case HCI_EVENT_CONNECTION_COMPLETE: {
            uint8_t status = hci_event_connection_complete_get_status(packet);
            bd_addr_t addr;
            hci_event_connection_complete_get_bd_addr(packet, addr);
            log_negotiation("HCI ACL complete: peer=%s handle=0x%04X status=0x%02X\n",
                            bd_addr_to_str(addr), hci_event_connection_complete_get_connection_handle(packet), status);
            const bool cancelled = page_in_flight_.load() && memcmp(addr, page_peer_.data(), 6) == 0 &&
                                   page_release_requested_.load();
            if (page_in_flight_.load() && memcmp(addr, page_peer_.data(), 6) == 0) {
                page_in_flight_.store(false);
                page_release_requested_.store(false);
                page_cancel_sent_ = false;
                if (cancelled && !status) gap_disconnect(hci_event_connection_complete_get_connection_handle(packet));
            }
            if (security_stage_.load() == connection_session::SecurityStage::WaitAcl) {
                bool matching;
                {
                    std::lock_guard<std::mutex> guard(peer_mutex_);
                    matching = outgoing_pending_ && memcmp(addr, remote_addr_be_, 6) == 0;
                }
                if (matching) {
                    if (status)
                        fail_profile_connection(cancelled ? "automatic page yielded to bonded incoming request" : status == ERROR_CODE_PAGE_TIMEOUT     ? "HCI page timeout"
                                                                                                              : status == ERROR_CODE_COMMAND_DISALLOWED ? "HCI controller busy (ACL command disallowed)"
                                                                                                                                                        : "HCI ACL connection",
                                                status);
                    else if (hci_event_connection_complete_get_link_type(packet) == 1) {
                        if (cancelled) {
                            fail_profile_connection("automatic page yielded to bonded incoming request", ERROR_CODE_REMOTE_USER_TERMINATED_CONNECTION);
                            break;
                        }
                        auto waiting = connection_session::SecurityStage::WaitAcl;
                        security_stage_.compare_exchange_strong(waiting, connection_session::SecurityStage::OpenAcl);
                    }
                }
            }
            if (hci_event_connection_complete_get_link_type(packet) == 1) {
                std::lock_guard<std::mutex> guard(peer_mutex_);
                if (standby_acl_requested_ && memcmp(addr, standby_acl_peer_.data(), 6) == 0) {
                    standby_acl_requested_ = false;
                    if (!status && standby_peer(addr) && !a2dp_cid_.load()) {
                        link_key_t key{};
                        link_key_type_t type;
                        const bool bonded = gap_get_link_key_for_bd_addr(addr, key, &type);
                        SecureZeroMemory(key, sizeof(key));
                        if (bonded) {
                            standby_acl_handle_ = hci_event_connection_complete_get_connection_handle(packet);
                            standby_acl_ready_at_ = GetTickCount64() + 500;
                            log_negotiation("Bonded receiver ACL ready: elapsed=%llu ms; waiting briefly for AVDTP signal\n",
                                            static_cast<unsigned long long>(GetTickCount64() - standby_request_at_));
                        }
                    }
                }
            }
            if (status != 0) {
                fprintf(stderr, "BTstack: HCI connection to %02X:%02X:%02X:%02X:%02X:%02X "
                                "FAILED: 0x%02X (%s)\n",
                        addr[0], addr[1], addr[2], addr[3], addr[4], addr[5],
                        status, hci_error_string(status));
            } else {
                fprintf(stderr, "BTstack: HCI ACL connection established to "
                                "%02X:%02X:%02X:%02X:%02X:%02X\n",
                        addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
            }
            break;
        }

        case HCI_EVENT_REMOTE_NAME_REQUEST_COMPLETE: {
            if (size < 9) break;
            bd_addr_t addr;
            hci_event_remote_name_request_complete_get_bd_addr(packet, addr);
            const auto status = hci_event_remote_name_request_complete_get_status(packet);
            const auto *start = hci_event_remote_name_request_complete_get_remote_name(packet);
            const auto *end = std::find(start, start + std::min<unsigned>(size - 9, 248), char{0});
            if (scan_name_in_flight_.load() && scan_name_index_ < discovered_devices_.size()) {
                auto &device = discovered_devices_[scan_name_index_];
                if (memcmp(addr, device.address, 6) == 0) {
                    scan_name_in_flight_.store(false);
                    if (!scan_name_deadline_) break;
                    if (!status) device.name.assign(start, end - start);
                    scan_name_deadline_ = 0;
                    log_negotiation("Inquiry Remote Name Complete: status=0x%02X name=%s\n", status, device.name.c_str());
                    signal_event(inquiry_event_, true);
                    break;
                }
            }
            const std::string address = bd_addr_to_str(addr);
            std::string name;
            {
                std::lock_guard<std::mutex> guard(remote_name_mutex_);
                if (remote_name_request_.address != address) {
                    log_negotiation("Remote Name ignored: peer=%s no matching request\n", address.c_str());
                    break;
                }
                const auto request = std::exchange(remote_name_request_, {});
                if (!status && request.cid == a2dp_cid_.load() &&
                    remote_name_.accept(request, address, std::string(start, end)))
                    name = remote_name_.name;
            }
            log_negotiation("Remote Name Complete: peer=%s status=0x%02X name=%s\n", address.c_str(), status, name.c_str());
            if (name.empty()) break;
            if (name_callback_) name_callback_(address, name);
            if (!connected_.load()) break;
            if (airpods::candidate(name)) {
                if (!headset_control())
                    select_headset_control(airpods::open, true);
                else if (headset_control() == airpods::open && !aap_pro_family_.exchange(true)) {
                    update_airpods_readiness();
                    notify_headset_status();
                }
            }
            if (!headset_control() && remote_caps_.ssc && codec_policy::buds_pro_44k_profile(name))
                select_headset_control(buds::open);
            break;
        }

        case GAP_EVENT_INQUIRY_RESULT: {
            bd_addr_t addr;
            gap_event_inquiry_result_get_bd_addr(packet, addr);
            uint32_t cod = gap_event_inquiry_result_get_class_of_device(packet);
            int8_t rssi = gap_event_inquiry_result_get_rssi(packet);
            const char *name = "";
            uint8_t name_len = 0;
            if (gap_event_inquiry_result_get_name_available(packet)) {
                name_len = gap_event_inquiry_result_get_name_len(packet);
                name = (const char *)gap_event_inquiry_result_get_name(packet);
            }
            fprintf(stderr, "BTstack: Inquiry result: %02X:%02X:%02X:%02X:%02X:%02X "
                            "CoD=0x%06X RSSI=%d name=%.*s\n",
                    addr[0], addr[1], addr[2], addr[3], addr[4], addr[5],
                    cod, rssi, name_len, name);
            fflush(stderr);
            if (standby_inquiry_active_.load()) {
                std::lock_guard<std::mutex> guard(peer_mutex_);
                if (standby_peer(addr)) {
                    std::string address = bd_addr_to_str(addr);
                    if (std::find(standby_observations_.begin(), standby_observations_.end(), address) == standby_observations_.end()) {
                        log_negotiation("Standby observed registered peer=%s RSSI=%d\n", address.c_str(), rssi);
                        standby_observations_.push_back(std::move(address));
                    }
                }
            }
            if (inquiry_active_.load()) {
                inquiry_found_count_.fetch_add(1);
                DiscoveredDevice dev;
                memcpy(dev.address, addr, 6);
                dev.name = std::string(name, name_len);
                dev.cod = cod;
                dev.rssi = rssi;
                const auto existing = std::find_if(discovered_devices_.begin(), discovered_devices_.end(), [&](const DiscoveredDevice &item) {
                    return memcmp(item.address, dev.address, sizeof(dev.address)) == 0;
                });
                if (existing == discovered_devices_.end())
                    discovered_devices_.push_back(std::move(dev));
                else if (!dev.name.empty())
                    existing->name = std::move(dev.name);
            }
            break;
        }

        case GAP_EVENT_INQUIRY_COMPLETE:
            if (standby_inquiry_active_.exchange(false)) {
                if (!standby_inquiry_cancelled_ && size >= 3 && !packet[2]) {
                    std::lock_guard<std::mutex> guard(peer_mutex_);
                    completed_observations_ = std::move(standby_observations_);
                }
                log_negotiation("Auto-connect standby inquiry complete: status=0x%02X elapsed=%llu ms\n",
                                size >= 3 ? packet[2] : 0,
                                static_cast<unsigned long long>(GetTickCount64() - standby_inquiry_start_));
                if (standby_cb_) standby_cb_();
                break;
            }
            fprintf(stderr, "BTstack: Inquiry complete (%u devices found)\n",
                    inquiry_found_count_.load());
            fflush(stderr);
            if (!inquiry_active_.exchange(false)) break;
            if (scan_cancel_requested_.load() || scan_cancel_sent_) {
                signal_event(inquiry_event_, true);
                break;
            }
            {
                std::lock_guard<std::mutex> guard(remote_name_mutex_);
                if (remote_name_request_.cid) {
                    signal_event(inquiry_event_, true);
                    break;
                }
            }
            for (size_t i = 0; i < discovered_devices_.size(); ++i) {
                const auto &device = discovered_devices_[i];
                if (!device.name.empty() || (device.cod & 0x1f00) != 0x0400) continue;
                if (gap_remote_name_request(device.address, 2, 0) == 0) {
                    scan_name_in_flight_.store(true);
                    scan_name_index_ = i;
                    scan_name_deadline_ = GetTickCount64() + 2500;
                    log_negotiation("Inquiry Remote Name Request: no EIR name\n");
                    break;
                }
            }
            if (!scan_name_deadline_) signal_event(inquiry_event_, true);
            break;

        case GAP_EVENT_SECURITY_LEVEL: {
            const auto handle = gap_event_security_level_get_handle(packet);
            const auto level = gap_event_security_level_get_security_level(packet);
            const auto required = gap_get_security_level();
            const auto status = gap_event_security_level_get_status(packet);
            log_negotiation("GAP security: handle=0x%04X achieved=%u required=%u status=0x%02X\n",
                            handle, level, required, status);
            if (security_stage_.load() == connection_session::SecurityStage::WaitSecurity && handle == security_handle_) {
                if (connection_session::authenticated_acl(security_handle_, handle, level, required, status)) {
                    auto waiting = connection_session::SecurityStage::WaitSecurity;
                    security_stage_.compare_exchange_strong(waiting, connection_session::SecurityStage::StartProfile);
                } else
                    fail_profile_connection("GAP authentication/encryption", status ? status : ERROR_CODE_INSUFFICIENT_SECURITY);
            }
            break;
        }

        case HCI_EVENT_DISCONNECTION_COMPLETE: {
            const auto handle = hci_event_disconnection_complete_get_connection_handle(packet);
            const auto reason = hci_event_disconnection_complete_get_reason(packet);
            auto retiring = handle;
            if (hci_event_disconnection_complete_get_status(packet) == 0 &&
                retiring_acl_.compare_exchange_strong(retiring, HCI_CON_HANDLE_INVALID))
                log_negotiation("ACL stall disconnect confirmed: handle=0x%04X reason=0x%02X\n", handle, reason);
            if (handle == session_acl_handle_.load()) {
                disconnect_reason_.store(reason);
                connect_result_.store(false);
                stream_result_.store(false);
                start_result_.store(false);
                SetEvent(connect_event_);
                auto pending = connection_session::CodecResult::Pending;
                codec_result_.compare_exchange_strong(pending, connection_session::CodecResult::Released);
                SetEvent(stream_event_);
                SetEvent(start_event_);
            }
            const auto stage = security_stage_.load();
            if ((stage == connection_session::SecurityStage::WaitSecurity ||
                 stage == connection_session::SecurityStage::StartProfile ||
                 stage == connection_session::SecurityStage::WaitPeerProfile) &&
                handle == security_handle_)
                fail_profile_connection("ACL disconnected before AVDTP", reason);
            {
                std::lock_guard<std::mutex> guard(peer_mutex_);
                if (handle == standby_acl_handle_) {
                    standby_acl_ready_at_ = 0;
                    standby_acl_handle_ = HCI_CON_HANDLE_INVALID;
                }
            }
            log_negotiation("HCI ACL disconnected: handle=0x%04X reason=0x%02X\n", handle, reason);
            break;
        }

        case HCI_EVENT_A2DP_META:
            handle_a2dp_event(packet, size);
            break;

        case HCI_EVENT_AVRCP_META:
            handle_avrcp_event(packet, size);
            break;

        default:
            break;
        }
    }
}

void BtStackTransport::handle_a2dp_event(uint8_t *packet, uint16_t size) {
    (void)size;
    uint8_t subevent = hci_event_a2dp_meta_get_subevent_code(packet);

    using connection_session::CodecResult;
    switch (subevent) {

    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED: {
        const uint8_t status = a2dp_subevent_signaling_connection_established_get_status(packet);
        const auto cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(packet);
        bd_addr_t peer;
        a2dp_subevent_signaling_connection_established_get_bd_addr(packet, peer);
        bool reject = false;
        bool defer_discovery = false, legacy_probe = false;
        const auto *avdtp = avdtp_get_connection_for_avdtp_cid(cid);
        const bool local_initiator = avdtp && avdtp->a2dp_source_config_process.outgoing_active;
        {
            std::lock_guard<std::mutex> guard(peer_mutex_);
            using connection_session::SignalingEvent;
            const auto *candidate = standby_peer(peer);
            const auto event = connection_session::classify_signaling(
                a2dp_cid_.load(), cid, status == ERROR_CODE_SUCCESS, outgoing_pending_,
                memcmp(peer, remote_addr_be_, 6) == 0,
                candidate != nullptr);
            if (event == SignalingEvent::Current || event == SignalingEvent::Outgoing) {
                defer_discovery = status == ERROR_CODE_SUCCESS && requested_vvt_profile_;
                legacy_probe = adaptive_reprobe_;
                const auto stage = security_stage_.exchange(connection_session::SecurityStage::Idle);
                if (stage != connection_session::SecurityStage::Idle && stage != connection_session::SecurityStage::Profile)
                    log_negotiation("Receiver opened AVDTP before outbound fallback: CID=%u\n", cid);
                a2dp_cid_.store(cid);
                outgoing_pending_ = false;
            } else if (event == SignalingEvent::Incoming) {
                link_key_t key;
                link_key_type_t type;
                const bool bonded = gap_get_link_key_for_bd_addr(peer, key, &type);
                SecureZeroMemory(key, sizeof(key));
                reject = !bonded;
                if (bonded) {
                    requested_vvt_profile_ = candidate->vvt_profile;
                    adaptive_reprobe_ = false;
                    prefer_local_signaling_ = false;
                    defer_discovery = requested_vvt_profile_;
                    if (memcmp(remote_addr_be_, peer, 6) != 0) aap_pro_family_.store(false);
                    memcpy(remote_addr_be_, peer, 6);
                    has_remote_addr_ = true;
                    incoming_pending_ = true;
                    standby_acl_ready_at_ = 0;
                    disconnect_reason_.store(0);
                    signaling_released_at_.store(0);
                    signaling_failure_.store(0);
                    preflight_failure_.store(nullptr);
                    connection_tick_ = GetTickCount64();
                    remote_caps_ = {};
                    pnp_requested_.store(false);
                    pnp_epoch_.fetch_add(1);
                    pnp_result_.store(0);
                    disconnect_occurred_.store(false);
                    connect_result_.store(false);
                    ResetEvent(connect_event_);
                    a2dp_cid_.store(cid);
                    log_negotiation("Session receiver-initiated AVDTP signaling: peer=%s CID=%u saved-bond=1\n",
                                    bd_addr_to_str(peer), cid);
                }
            } else {
                reject = event == SignalingEvent::Reject;
                if (!reject) break;
            }
        }
        if (reject) {
            a2dp_source_disconnect(cid);
            break;
        }
        if (status != ERROR_CODE_SUCCESS) {
            a2dp_cid_.store(0);
            signaling_failure_.store(status);
            log_negotiation("A2DP signaling connection failed: status=0x%02X (%s)\n", status,
                            status == L2CAP_CONNECTION_PIN_OR_LINK_KEY_MISSING ? "PIN or link key missing" : status == L2CAP_CONNECTION_RESPONSE_RESULT_REFUSED_SECURITY ? "L2CAP security refused; saved bond retained"
                                                                                                         : status == SDP_SERVICE_NOT_FOUND                               ? "SDP Audio Sink not found"
                                                                                                                                                                         : "see HCI/SDP trace");
            connect_result_.store(false);
            signal_event(connect_event_, false);
            SetEvent(disconnect_event_);
        } else {
            {
                std::lock_guard<std::mutex> guard(remote_name_mutex_);
                remote_name_.reset(bd_addr_to_str(peer), cid);
                remote_name_attempts_ = 0;
                remote_name_retry_at_ = 0;
            }
            configuration_sent_at_.fill(0);
            last_avdtp_success_.store("signaling");
            local_disconnect_cid_.store(0);
            receiver_initiated_.store(!local_initiator);
            session_acl_handle_.store(a2dp_subevent_signaling_connection_established_get_con_handle(packet));
            link_mode_ = 0;
            log_negotiation("AVDTP signaling ready: handle=0x%04X CID=%u elapsed=%llu ms\n", session_acl_handle_.load(), cid,
                            static_cast<unsigned long long>(GetTickCount64() - connection_tick_.load()));
            ssc_a2dp_defer_source_discovery(defer_discovery ? cid : 0);
            ssc_a2dp_discover_incoming_now(!local_initiator && !defer_discovery ? cid : 0);
            ssc_a2dp_set_legacy_probe(legacy_probe ? cid : 0);
            log_negotiation("AVDTP discovery policy: CID=%u signaling=%s policy=%s\n", cid,
                            local_initiator ? "local-initiated" : "peer-initiated",
                            legacy_probe ? "dual-request Adaptive reprobe" : "modern-first");
            if (defer_discovery) {
                log_negotiation("VVT-1: deferring Discover on signaling CID=%u\n", cid);
            }
            if (standby_cb_) standby_cb_();
            /* Don't signal yet — wait for capability discovery to complete */
        }
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CAPABILITY: {
        if (size < 11) break;
        if (a2dp_subevent_signaling_media_codec_other_capability_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        /* Remote device reports a vendor codec capability on one of its SEPs */
        uint8_t remote_seid =
            a2dp_subevent_signaling_media_codec_other_capability_get_remote_seid(packet);
        uint16_t info_len =
            a2dp_subevent_signaling_media_codec_other_capability_get_media_codec_information_len(packet);
        const uint8_t *info =
            a2dp_subevent_signaling_media_codec_other_capability_get_media_codec_information(packet);

        if (remote_seid < 1 || remote_seid > 62 || info_len > size - 11 || info_len < 6) {
            log_negotiation("AVDTP malformed vendor capability: SEID=%u declared=%u received=%u\n", remote_seid, info_len, size - 11);
            break;
        }
        {
            remote_caps_.media_codec_seps |= uint64_t{1} << remote_seid;
            const bool busy = remote_sep_busy(remote_seid);
            uint32_t vid = read_vendor_id(info);
            uint16_t cid = read_codec_id(info);
            const auto *avdtp = avdtp_get_connection_for_avdtp_cid(a2dp_cid_.load());
            log_negotiation("AVDTP vendor capability: SEID=%u vendor=0x%08X codec=0x%04X bytes=%u in_use=%d query=0x%02X\n",
                            remote_seid, vid, cid, info_len, busy, avdtp ? avdtp->initiator_signaling_packet.signal_identifier : 0);
            for (unsigned offset = 0; diagnostic::tracing() && offset < info_len; offset += 32) {
                char raw[32 * 3 + 1]{};
                for (unsigned i = 0; i < std::min<unsigned>(32, info_len - offset); ++i)
                    snprintf(raw + 3 * i, 4, "%02X ", info[offset + i]);
                log_negotiation("AVDTP vendor data: SEID=%u offset=%u %s\n", remote_seid, offset, raw);
            }

            if (const auto family = lhdc::version_bit(vid, cid)) {
                remote_caps_.lhdc_versions |= static_cast<uint8_t>(family);
                lhdc::Endpoint lhdc_endpoint{};
                const bool usable = lhdc::parse_v5(remote_seid, info, info_len, lhdc_endpoint);
                if (usable && !busy) {
                    auto &peers = remote_caps_.lhdc_v5_seps;
                    if (std::none_of(peers.begin(), peers.end(), [remote_seid](const auto &entry) { return entry.seid == remote_seid; }))
                        peers.push_back(lhdc_endpoint);
                }
                log_negotiation("LHDC family SEP=%u variant=0x%02X V5-intersection=%d occupied=%d\n", remote_seid, family, usable, busy);
            }
            if (adaptive::advertised(info, info_len)) {
                remote_caps_.adaptive_advertised = true;
                const auto candidate = adaptive::endpoint(remote_seid, info, info_len);
                const bool local_encoder = candidate.r1 ? AdaptiveEncoder::r1_available() : AdaptiveEncoder::available();
                if (candidate.stereo && !busy && local_encoder) {
                    auto &endpoints = remote_caps_.adaptive_seps;
                    const auto entry = std::find_if(endpoints.begin(), endpoints.end(), [remote_seid](const auto &ep) { return ep.seid == remote_seid; });
                    if (entry == endpoints.end())
                        endpoints.push_back(candidate);
                    else
                        *entry = candidate;
                }
                if (candidate.stereo && busy) remote_caps_.adaptive_busy = true;
                log_negotiation("aptX Adaptive SEID=%u bytes=%u remote=%s; local encoder=%s (48 kHz stereo)\n",
                                remote_seid, info_len, candidate.stereo ? (candidate.r1 ? "R1" : "R2") : adaptive::profile_reason(info, info_len),
                                local_encoder ? "self-test passed" : "unavailable");
            }
            if (busy) break;
            aptx::Endpoint endpoint{};
            if (aptx::parse_endpoint(remote_seid, info, info_len, endpoint))
                remote_caps_.aptx_seps.push_back(endpoint);
            if (vid == ldac::vendor && cid == ldac::codec && info_len == 8) {
                if ((info[6] & ldac::rates) && (info[7] & ldac::stereo))
                    remote_caps_.ldac_seps.push_back({remote_seid, info[6], info[7]});
                log_negotiation("LDAC capability: SEID=%u rates=0x%02X channels=0x%02X\n", remote_seid, info[6], info[7]);
            }
            if (vid == SSC_VENDOR_ID && cid == SSC_CODEC_ID && info_len >= 7) {
                const auto flags = info[6];
                remote_caps_.ssc = true;
                remote_caps_.ssc_seps.push_back({remote_seid, flags});
                remote_caps_.ssc_cap |= flags;
                remote_caps_.ssc_uhq |= (flags & codec_policy::SSC_UHQ) != 0;
                log_negotiation("SSC capability: SEID=%u flags=0x%02X 44.1=%d 48=%d HiFi=%d UHQ=%d 0x08=%d\n",
                                remote_seid, flags, !!(flags & codec_policy::SSC_RATE_44100), !!(flags & codec_policy::SSC_RATE_48000),
                                !!(flags & codec_policy::SSC_HIFI), !!(flags & codec_policy::SSC_UHQ), !!(flags & codec_policy::SSC_LIMITED));
            }
        }
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CAPABILITY: {
        if (a2dp_subevent_signaling_media_codec_sbc_capability_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        uint8_t remote_seid =
            a2dp_subevent_signaling_media_codec_sbc_capability_get_remote_seid(packet);
        const audio_codec_config::SbcCaps cap{remote_seid,
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_sampling_frequency_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_channel_mode_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_block_length_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_subbands_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_allocation_method_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_min_bitpool_value(packet),
                                              a2dp_subevent_signaling_media_codec_sbc_capability_get_max_bitpool_value(packet)};
        if (remote_seid > 0 && remote_seid <= 62)
            remote_caps_.media_codec_seps |= uint64_t{1} << remote_seid;
        if (remote_sep_busy(remote_seid)) break;
        remote_caps_.sbc = true;
        remote_caps_.sbc_seps.push_back(cap);
        log_negotiation("AVDTP SBC capability SEID=%u rates=0x%02X modes=0x%02X blocks=0x%02X subbands=0x%02X allocation=0x%02X pool=%u..%u\n",
                        cap.seid, cap.rates, cap.channels, cap.blocks, cap.subbands, cap.allocation, cap.minimum, cap.maximum);
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CAPABILITY: {
        if (a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        uint8_t remote_seid =
            a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_remote_seid(packet);
        const audio_codec_config::AacCaps cap{remote_seid,
                                              a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_object_type_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_channels_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_sampling_frequency_bitmap(packet),
                                              a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_bit_rate(packet)};
        if (remote_seid > 0 && remote_seid <= 62)
            remote_caps_.media_codec_seps |= uint64_t{1} << remote_seid;
        if (remote_sep_busy(remote_seid)) break;
        remote_caps_.aac = true;
        remote_caps_.aac_seps.push_back(cap);
        log_negotiation("AVDTP AAC capability SEID=%u object=0x%02X rates=0x%03X channels=0x%02X bitrate=%u\n",
                        cap.seid, cap.object, cap.rates, cap.channels, cap.bitrate);
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_CAPABILITIES_DONE:
        if (a2dp_subevent_signaling_capabilities_done_get_a2dp_cid(packet) == a2dp_cid_.load()) {
            const auto seid = a2dp_subevent_signaling_capabilities_done_get_remote_seid(packet);
            if (seid > 0 && seid <= 62 && !(remote_caps_.failed_seps & (uint64_t{1} << seid)))
                remote_caps_.completed_seps |= uint64_t{1} << seid;
            log_negotiation("AVDTP capability query finished: SEID=%u\n", seid);
        }
        break;

    case A2DP_SUBEVENT_SIGNALING_CAPABILITIES_COMPLETE: {
        if (a2dp_subevent_signaling_capabilities_complete_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        const auto &caps = remote_caps_;
        remote_caps_.discovery_incomplete = (caps.audio_sink_seps & ~(caps.completed_seps & caps.media_codec_seps)) != 0;
        log_negotiation("AVDTP capabilities complete: elapsed=%llu ms sink_mask=%016llX busy=%016llX received=%016llX rejected=%016llX codec_TLV=%016llX\n",
                        static_cast<unsigned long long>(GetTickCount64() - connection_tick_.load()),
                        static_cast<unsigned long long>(caps.audio_sink_seps), static_cast<unsigned long long>(caps.busy_seps),
                        static_cast<unsigned long long>(caps.completed_seps), static_cast<unsigned long long>(caps.failed_seps),
                        static_cast<unsigned long long>(caps.media_codec_seps));
        log_negotiation("aptX Adaptive discovery: advertised=%d compatible_SEPs=%zu occupied=%d local_encoder=%d incomplete=%d\n",
                        caps.adaptive_advertised, caps.adaptive_seps.size(), caps.adaptive_busy, adaptive_seid_ != 0, caps.discovery_incomplete);
        last_avdtp_success_.store("capability discovery");
        /* All SEP capabilities have been discovered */
        fprintf(stderr, "BTstack: Capability discovery complete (SBC=%d, AAC=%d, SSC=%d)\n",
                remote_caps_.sbc, remote_caps_.aac, remote_caps_.ssc);
        connected_.store(true);
        connect_result_.store(true);
        signal_event(connect_event_, true);

        /* Establish AVRCP connection for volume control */
        if (has_remote_addr_) {
            uint16_t avrcp_cid_tmp = 0;
            uint8_t rc = avrcp_connect(remote_addr_be_, &avrcp_cid_tmp);
            if (rc != ERROR_CODE_SUCCESS) {
                fprintf(stderr, "BTstack: AVRCP connect request failed (0x%02x)\n", rc);
            }
        }
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION: {
        if (size < 18) break;
        const auto local_seid = a2dp_subevent_signaling_media_codec_sbc_configuration_get_local_seid(packet);
        const auto remote_seid = a2dp_subevent_signaling_media_codec_sbc_configuration_get_remote_seid(packet);
        if (local_seid == local_seid_ && remote_seid == remote_seid_ &&
            a2dp_subevent_signaling_media_codec_sbc_configuration_get_a2dp_cid(packet) == a2dp_cid_.load()) {
            const auto rate = a2dp_subevent_signaling_media_codec_sbc_configuration_get_sampling_frequency(packet);
            const auto mode = a2dp_subevent_signaling_media_codec_sbc_configuration_get_channel_mode(packet);
            const auto blocks = a2dp_subevent_signaling_media_codec_sbc_configuration_get_block_length(packet);
            const auto subbands = a2dp_subevent_signaling_media_codec_sbc_configuration_get_subbands(packet);
            const auto allocation = a2dp_subevent_signaling_media_codec_sbc_configuration_get_allocation_method(packet);
            const auto bitpool = a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(packet);
            const bool matches = selected_codec_ != AudioCodec::SbcXq ||
                                 (mode == AVDTP_CHANNEL_MODE_DUAL_CHANNEL && blocks == 16 && subbands == 8 &&
                                  allocation == AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS && bitpool == sbc_bitpool_);
            log_negotiation("SBC configured: rate=%u mode=%u blocks=%u subbands=%u allocation=%u pool=%u matches=%d\n",
                            rate, mode, blocks, subbands, allocation, bitpool, matches);
            if (matches) negotiated_rate_.store(rate);
        }
        fprintf(stderr, "BTstack: SBC configured (local=%u, remote=%u)\n", local_seid, remote_seid);
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CONFIGURATION: {
        uint8_t local_seid =
            a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_local_seid(packet);
        uint8_t remote_seid =
            a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_remote_seid(packet);
        if (local_seid == local_seid_ && remote_seid == remote_seid_ && selected_codec_ == AudioCodec::AAC &&
            a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_a2dp_cid(packet) == a2dp_cid_.load())
            negotiated_rate_.store(a2dp_subevent_signaling_media_codec_mpeg_aac_configuration_get_sampling_frequency(packet));
        fprintf(stderr, "BTstack: AAC configured (local=%u, remote=%u)\n", local_seid, remote_seid);
        break;
    }

    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_OTHER_CONFIGURATION: {
        if (size < 13) break;
        /* Vendor codec configuration has been set */
        uint8_t local_seid =
            a2dp_subevent_signaling_media_codec_other_configuration_get_local_seid(packet);
        uint8_t remote_seid =
            a2dp_subevent_signaling_media_codec_other_configuration_get_remote_seid(packet);
        const auto cid = a2dp_subevent_signaling_media_codec_other_configuration_get_a2dp_cid(packet);
        const auto length = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information_len(packet);
        const auto *data = a2dp_subevent_signaling_media_codec_other_configuration_get_media_codec_information(packet);
        if (length > size - 13) break;
        if (selected_codec_ == AudioCodec::LhdcV5 && cid == a2dp_cid_.load() &&
            local_seid == local_seid_ && remote_seid == remote_seid_ && length == lhdc_config_.size() &&
            std::equal(lhdc_config_.begin(), lhdc_config_.end(), data)) {
            negotiated_rate_.store(sample_rate_);
            log_negotiation("LHDC V5 SetConfiguration accepted: rate=%u depth=%u\n", sample_rate_, lhdc_config_[7] & 2 ? 24 : 16);
        }
        if (selected_codec_ == AudioCodec::AptxAdaptive && cid == a2dp_cid_.load() &&
            local_seid == local_seid_ && remote_seid == remote_seid_ && length == adaptive_configuration_length_ &&
            size >= 13 + length && std::equal(adaptive_configuration_.begin(), adaptive_configuration_.begin() + length, data))
            negotiated_rate_.store(adaptive::rate);
        if (cid == a2dp_cid_.load() && local_seid == local_seid_ && remote_seid == remote_seid_ && aptx::supported(selected_codec_)) {
            for (const auto &sep : remote_caps_.aptx_seps) {
                if (sep.seid == remote_seid && sep.wire.kind == selected_codec_ && length == sep.wire.length &&
                    read_vendor_id(data) == sep.wire.vendor && read_codec_id(data) == sep.wire.codec)
                    negotiated_rate_.store(aptx::decode_rate(data[6]));
            }
        }
        if (cid == a2dp_cid_.load() && local_seid == local_seid_ && remote_seid == remote_seid_ &&
            length == 8 && read_vendor_id(data) == ldac::vendor && read_codec_id(data) == ldac::codec &&
            data[7] == ldac::stereo) {
            const auto rate = ldac::rate_for(data[6]);
            log_negotiation("LDAC AVDTP accepted local=%u remote=%u rate=%u Hz\n", local_seid, remote_seid, rate);
            negotiated_rate_.store(rate);
        }
        if (cid == a2dp_cid_.load() && local_seid == local_seid_ && remote_seid == remote_seid_ &&
            length == 7 && read_vendor_id(data) == SSC_VENDOR_ID && read_codec_id(data) == SSC_CODEC_ID) {
            const auto rate = codec_policy::ssc_wire_rate(data[6]);
            log_negotiation("SSC AVDTP accepted local=%u remote=%u config=0x%02X rate=%u Hz\n", local_seid, remote_seid, data[6], rate);
            if (data[6] == requested_ssc_config_) negotiated_rate_.store(rate);
        }
        break;
    }

    case A2DP_SUBEVENT_STREAM_ESTABLISHED: {
        if (a2dp_subevent_stream_established_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        uint8_t status = a2dp_subevent_stream_established_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            log_negotiation("BTstack: Stream establishment failed (0x%02x)\n", status);
            stream_result_.store(false);
        } else {
            if (a2dp_subevent_stream_established_get_local_seid(packet) != local_seid_ ||
                a2dp_subevent_stream_established_get_remote_seid(packet) != remote_seid_) break;
            last_avdtp_success_.store("media channel open");
            /* Cache media MTU on the BTstack thread (safe to call here) */
            int max = a2dp_max_media_payload_size(a2dp_cid_, local_seid_);
            media_mtu_ = (max > 0) ? (uint16_t)max : 0;
            log_negotiation("BTstack: Stream established (local=%u, remote=%u, media payload MTU=%u, HCI ACL=%u)\n",
                            local_seid_, remote_seid_, media_mtu_, hci_max_acl_data_packet_length());
            const bool rate_matches = negotiated_rate_.load() == sample_rate_;
            if (!rate_matches)
                log_negotiation("Codec configuration mismatch: encoder=%u Hz, accepted=%u Hz\n", sample_rate_, negotiated_rate_.load());
            stream_result_.store(rate_matches);
        }
        auto pending = CodecResult::Pending;
        codec_result_.compare_exchange_strong(pending, stream_result_.load() ? CodecResult::Ready : CodecResult::Invalid);
        signal_event(stream_event_, stream_result_.load());
        break;
    }

    case A2DP_SUBEVENT_STREAM_STARTED: {
        if (!connection_session::accepts_media_event(a2dp_cid_.load(), local_seid_,
                                                     a2dp_subevent_stream_started_get_a2dp_cid(packet), a2dp_subevent_stream_started_get_local_seid(packet))) break;
        if (streaming_.exchange(true)) break;
        reset_media_playout();
        last_avdtp_success_.store("Start accepted");
        log_negotiation("AVDTP START accepted: elapsed=%llu ms\n",
                        static_cast<unsigned long long>(GetTickCount64() - connection_tick_.load()));
        if (link_mode_ == 2 && (selected_codec_ == AudioCodec::LDAC || selected_codec_ == AudioCodec::AptxLl))
            log_negotiation("Exit Sniff Mode at media start: result=0x%02X\n", gap_sniff_mode_exit(session_acl_handle_.load()));
        start_result_.store(true);
        signal_event(start_event_, true);

        ssc_media_samples_to_log_ = selected_codec_ == AudioCodec::SSC ? 2 : 0;
        // The producer schedules the first packet after the configured pre-roll.
        break;
    }

    case A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
        if (size < 6 || !connection_session::accepts_media_event(a2dp_cid_.load(), local_seid_,
                                                                 a2dp_subevent_streaming_can_send_media_packet_now_get_a2dp_cid(packet),
                                                                 a2dp_subevent_streaming_can_send_media_packet_now_get_local_seid(packet))) break;
        media_can_send_pending_ = false;
        if (!streaming_.load() || !a2dp_cid_) break;
        /* Peek one media packet, then send it OUTSIDE the lock
         * so send_mutex isn't held during the L2CAP write (which can
         * block the WASAPI thread trying to enqueue in send_media). */
        {
            static uint32_t diag_can_send = 0;
            static uint32_t diag_tx_ok = 0;
            static uint32_t diag_tx_err = 0;
            static DWORD diag_last = 0;
            diag_can_send++;
            MediaPacket pkt;
            const bool raw = aptx::raw(selected_codec_);
            bool drop_head = false;
            bool failed = false;
            bool retry = false;
            bool have_packet = false;
            {
                std::lock_guard<std::mutex> lock(send_mutex_);
                const auto requested = media_queue_tail_;
                discard_expired_media(media_now_us());
                if (media_queue_count_.load() && requested == media_queue_tail_ && !media_queue_[media_queue_tail_].new_segment) {
                    pkt = media_queue_[media_queue_tail_];
                    have_packet = true;
                }
            }
            if (have_packet) {
                if (ssc_media_samples_to_log_ && pkt.size) {
                    --ssc_media_samples_to_log_;
                    std::string prefix;
                    for (uint32_t i = 0; i < std::min<uint32_t>(pkt.size, 12); ++i) {
                        char hex[4];
                        snprintf(hex, sizeof(hex), "%02X ", static_cast<unsigned>(pkt.data[i]));
                        prefix += hex;
                    }
                    const auto rate = negotiated_rate_.load();
                    const auto header = codec_policy::ssc_frame_header(pkt.data, pkt.size, rate);
                    log_negotiation("SSC media: AVDTP=%u Hz RTP=%u bytes=%u header=%s bitrate=%u kbps expected_bytes=%u seq=%u prefix=%s\n",
                                    rate, pkt.timestamp, pkt.size,
                                    header.expected_bytes == pkt.size ? "matches" : "unexpected",
                                    header.bitrate_kbps, header.expected_bytes, header.sequence, prefix.c_str());
                }
                int max_payload = a2dp_max_media_payload_size(a2dp_cid_, local_seid_);
                if (max_payload > 0 && pkt.size <= (uint32_t)max_payload) {
                    uint8_t status;
                    if (raw) {
                        status = avdtp_source_stream_send_media_packet(a2dp_cid_, local_seid_, pkt.data, static_cast<uint16_t>(pkt.size));
                    } else {
                        std::array<uint8_t, codec_policy::rtp_header_bytes + sizeof(MediaPacket::data)> wire;
                        const uint32_t ssrc = selected_codec_ == AudioCodec::AptxAdaptive ? 0xa3 : 0x11223344;
                        audio_timing::media_rtp_header(wire.data(), media_sequence_, pkt.timestamp, pkt.marker, ssrc);
                        memcpy(wire.data() + codec_policy::rtp_header_bytes, pkt.data, pkt.size);
                        status = avdtp_source_stream_send_media_packet(a2dp_cid_, local_seid_, wire.data(),
                                                                       static_cast<uint16_t>(codec_policy::rtp_header_bytes + pkt.size));
                    }
                    if (status == BTSTACK_ACL_BUFFERS_FULL) {
                        retry = true;
                        media_credit_retries_.fetch_add(1);
                    } else if (status != ERROR_CODE_SUCCESS) {
                        failed = drop_head = true;
                        link_send_errors_.fetch_add(1);
                        send_failure_count_.fetch_add(1);
                        diag_tx_err++;
                    } else {
                        if (!raw) ++media_sequence_;
                        if (selected_codec_ == AudioCodec::AptxLl ||
                            (selected_codec_ == AudioCodec::LDAC && requested_vvt_profile_)) {
                            last_paced_send_us_ = media_now_us();
                            last_paced_samples_ = pkt.samples;
                        }
                        aac_partial_unit_ = selected_codec_ == AudioCodec::AAC && !pkt.marker;
                        drop_head = true;
                        const bool frame_count = selected_codec_ == AudioCodec::LDAC ||
                                                 selected_codec_ == AudioCodec::SBC || selected_codec_ == AudioCodec::SbcXq;
                        sent_payload_bytes_.fetch_add(pkt.size - (selected_codec_ == AudioCodec::LhdcV5
                                                                      ? lhdc::payload_header
                                                                      : static_cast<unsigned>(frame_count)));
                        sent_packets_.fetch_add(1);
                        if (!aac_partial_unit_) sent_samples_.fetch_add(pkt.samples, std::memory_order_relaxed);
                        const auto previous = sent_rtp_bytes_.fetch_add(pkt.size + (raw ? 0 : codec_policy::rtp_header_bytes), std::memory_order_relaxed);
                        if (!previous) {
                            const auto tick = GetTickCount64();
                            first_media_tick_.store(tick);
                            log_negotiation("First media accepted by transport: route=BTstack USB/WinUSB handle=0x%04X CID=%u codec=%u tick=%llu timestamp=%u bytes=%u MTU=%d\n",
                                            session_acl_handle_.load(), a2dp_cid_.load(), static_cast<unsigned>(selected_codec_),
                                            static_cast<unsigned long long>(tick), pkt.timestamp, pkt.size, max_payload);
                        }
                        first_media_sent_.store(true);
                        diag_tx_ok++;
                    }
                } else {
                    failed = drop_head = true;
                    link_send_errors_.fetch_add(1);
                    send_failure_count_.fetch_add(1);
                    diag_tx_err++;
                }
            }
            if (drop_head) {
                std::lock_guard<std::mutex> lock(send_mutex_);
                if (media_queue_count_.load()) {
                    pop_media_packet();
                    if (failed) lost_media_samples_.fetch_add(pkt.samples);
                    if (failed && selected_codec_ == AudioCodec::AAC) {
                        aac_partial_unit_ = false;
                        while (media_queue_count_.load() && media_queue_[media_queue_tail_].timestamp == pkt.timestamp) {
                            pop_media_packet();
                            media_expired_packets_.fetch_add(1);
                        }
                    }
                    update_media_queue_stats();
                }
            }
            DWORD now = GetTickCount();
            if (now - diag_last >= 2000) {
                diag_last = now;
                cstyle::fprint(stderr, cstyle::Tag::Data, "BTstack: ");
                fprintf(stderr, "CTX can_send=%u ok=%u err=",
                        diag_can_send, diag_tx_ok);
                if (diag_tx_err > 0)
                    cstyle::fprint(stderr, cstyle::Tag::Error, "%u", diag_tx_err);
                else
                    fprintf(stderr, "%u", diag_tx_err);
                fprintf(stderr, " q=%u\n", media_queue_count_.load());
            }
            /* Chain next CAN_SEND_NOW if queue still has data.
             * If empty, send_media() will trigger when new data arrives. */
            if (retry) {
                // A credit may be consumed by signaling before this write.
                // Defer re-arming so a synchronous CAN_SEND_NOW cannot recurse.
                schedule_media_timer(1000);
            } else {
                request_media_when_due();
            }
        }
        break;

    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        if (a2dp_subevent_stream_suspended_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        reset_media_playout();
        fprintf(stderr, "BTstack: Stream suspended\n");
        streaming_.store(false);
        break;

    case A2DP_SUBEVENT_STREAM_RELEASED:
        if (a2dp_subevent_stream_released_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        reset_media_playout();
        fprintf(stderr, "BTstack: Stream released\n");
        streaming_.store(false);
        break;

    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED: {
        if (a2dp_subevent_signaling_connection_released_get_a2dp_cid(packet) != a2dp_cid_.load()) break;
        {
            std::lock_guard<std::mutex> guard(peer_mutex_);
            incoming_pending_ = false;
            outgoing_pending_ = false;
            connected_.store(false);
            a2dp_cid_.store(0);
            connect_result_.store(false);
            stream_result_.store(false);
            start_result_.store(false);
            signaling_released_at_.store(GetTickCount64());
            disconnect_occurred_.store(true);
        }
        SetEvent(connect_event_);
        auto pending = CodecResult::Pending;
        codec_result_.compare_exchange_strong(pending, CodecResult::Released);
        SetEvent(stream_event_);
        SetEvent(start_event_);
        reset_media_playout();
        if (!preserve_headset_control_.load()) {
            close_buds();
            headset_control_.store(0);
        }
        const auto released_cid = a2dp_subevent_signaling_connection_released_get_a2dp_cid(packet);
        const auto locally_requested = local_disconnect_cid_.exchange(0) == released_cid;
        log_negotiation("AVDTP signaling released: CID=%u origin=%s last_success=%s HCI_reason=0x%02X\n",
                        released_cid, locally_requested ? "local-request" : "unattributed",
                        last_avdtp_success_.load(), disconnect_reason_.load());
        streaming_.store(false);
        media_queue_count_.store(0);
        if (avrcp_cid_) {
            avrcp_disconnect(avrcp_cid_);
            avrcp_cid_ = 0;
            remote_volume_.store(255);
        }
        signal_event(disconnect_event_, true);
        if (standby_cb_) standby_cb_();
        break;
    }

    case A2DP_SUBEVENT_COMMAND_REJECTED: {
        const auto cid = a2dp_subevent_command_rejected_get_a2dp_cid(packet);
        const auto seid = a2dp_subevent_command_rejected_get_local_seid(packet);
        const auto signal = a2dp_subevent_command_rejected_get_signal_identifier(packet);
        log_negotiation("AVDTP command unsuccessful: CID=%u local SEID=%u signal=0x%02X initiator=%u\n",
                        cid, seid, signal, a2dp_subevent_command_rejected_get_is_initiator(packet));
        if (cid == a2dp_cid_ && (seid == 0 || seid == local_seid_)) {
            if (signal == AVDTP_SI_SET_CONFIGURATION || signal == AVDTP_SI_OPEN) {
                auto pending = CodecResult::Pending;
                if (codec_result_.compare_exchange_strong(pending, CodecResult::Busy))
                    log_negotiation("AVDTP command ended without a matching peer error payload: CID=%u signal=0x%02X\n", cid, signal);
                stream_result_.store(false);
                SetEvent(stream_event_);
            } else if (signal == AVDTP_SI_START) {
                start_result_.store(false);
                SetEvent(start_event_);
            }
        }
        break;
    }

    default:
        break;
    }
}

void BtStackTransport::request_volume_notification(uint16_t cid, const char *reason) {
    volume_register_on_wire_ = false;
    volume_register_deadline_ = GetTickCount64() + 2000;
    const auto result = avrcp_controller_enable_notification(cid, AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED);
    if (result != ERROR_CODE_SUCCESS) volume_register_deadline_ = 0;
    log_negotiation("AVRCP volume register: CID=%u source=%s dispatch_status=0x%02X\n", cid, reason, result);
    // Leave a rejected dispatch visible in diagnostics. Do not start polling
    // a peer that stopped answering notifications.
}

void BtStackTransport::handle_avrcp_event(uint8_t *packet, uint16_t size) {
    if (size < 3) return;
    uint8_t subevent = packet[2];

    switch (subevent) {
    case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED: {
        uint8_t status = avrcp_subevent_connection_established_get_status(packet);
        uint16_t cid = avrcp_subevent_connection_established_get_avrcp_cid(packet);
        if (status != ERROR_CODE_SUCCESS) {
            log_negotiation("AVRCP connection failed: CID=%u status=0x%02X\n", cid, status);
            break;
        }
        bd_addr_t peer;
        avrcp_subevent_connection_established_get_bd_addr(packet, peer);
        if (!connected_.load() || memcmp(peer, remote_addr_be_, 6) != 0 || (avrcp_cid_ && avrcp_cid_ != cid)) {
            avrcp_disconnect(cid);
            break;
        }
        avrcp_cid_ = cid;
        rejected_volume_steps_.store(0);
        absolute_volume_rejected_.store(false);
        volume_channel_epoch_.fetch_add(1);
        pending_volume_steps_ = 0;
        volume_command_until_ = 0;
        remote_volume_.store(255);
        last_peer_volume_request_ = 255;
        volume_rearm_at_ = 0;
        request_volume_notification(cid, "initial subscription");
        break;
    }

    case AVRCP_SUBEVENT_CONNECTION_RELEASED:
        if (avrcp_subevent_connection_released_get_avrcp_cid(packet) != avrcp_cid_) break;
        fprintf(stderr, "BTstack: AVRCP disconnected (cid=0x%04x)\n",
                avrcp_subevent_connection_released_get_avrcp_cid(packet));
        avrcp_cid_ = 0;
        volume_register_deadline_ = 0;
        volume_rearm_at_ = 0;
        remote_volume_.store(255);
        break;

    case AVRCP_SUBEVENT_NOTIFICATION_STATE:
        if (size >= 8 && avrcp_subevent_notification_state_get_avrcp_cid(packet) == avrcp_cid_.load() &&
            avrcp_subevent_notification_state_get_event_id(packet) == AVRCP_NOTIFICATION_EVENT_VOLUME_CHANGED) {
            volume_register_deadline_ = 0;
            log_negotiation("AVRCP volume register response: status=0x%02X enabled=%u\n",
                            avrcp_subevent_notification_state_get_status(packet),
                            avrcp_subevent_notification_state_get_enabled(packet));
        }
        break;

    case AVRCP_SUBEVENT_NOTIFICATION_VOLUME_CHANGED: {
        if (size < 7 || !avrcp_cid_ || avrcp_subevent_notification_volume_changed_get_avrcp_cid(packet) != avrcp_cid_) break;
        const auto code = avrcp_subevent_notification_volume_changed_get_command_type(packet);
        const auto volume = avrcp_subevent_notification_volume_changed_get_absolute_volume(packet);
        if (code == AVRCP_CTYPE_NOTIFY && volume <= 127) {
            log_negotiation("AVRCP RX peer SetAbsoluteVolume: old_request=%u requested=%u reply=handled-by-target local_gain=unchanged\n",
                            last_peer_volume_request_, volume);
            last_peer_volume_request_ = volume;
            volume_report_sequence_.fetch_add(1, std::memory_order_relaxed);
        } else if ((code == AVRCP_CTYPE_RESPONSE_INTERIM || code == AVRCP_CTYPE_RESPONSE_CHANGED_STABLE) && volume <= 127) {
            volume_register_deadline_ = 0;
            const auto previous = remote_volume_.exchange(volume);
            log_negotiation("AVRCP RX device volume report: type=0x%02X previous=%u current=%u local_gain=unchanged\n",
                            code, previous, volume);
            if (previous != volume) {
                volume_report_sequence_.fetch_add(1, std::memory_order_relaxed);
                if (volume_changed_cb_) volume_changed_cb_(volume);
            }
        }
        break;
    }

    case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE: {
        if (size < 7 || !avrcp_cid_ || avrcp_subevent_set_absolute_volume_response_get_avrcp_cid(packet) != avrcp_cid_) break;
        const auto code = avrcp_subevent_set_absolute_volume_response_get_command_type(packet);
        const auto volume = avrcp_subevent_set_absolute_volume_response_get_absolute_volume(packet);
        volume_command_until_ = 0;
        log_negotiation("AVRCP volume absolute response: response=0x%02X previous=%u raw=%u\n",
                        code, remote_volume_.load(), volume);
        if (code == AVRCP_CTYPE_RESPONSE_ACCEPTED && volume <= 127) {
            const auto previous = remote_volume_.exchange(volume);
            if (previous != volume) {
                volume_report_sequence_.fetch_add(1, std::memory_order_relaxed);
                if (volume_changed_cb_) volume_changed_cb_(volume);
            }
        } else if (code == AVRCP_CTYPE_RESPONSE_NOT_IMPLEMENTED || code == AVRCP_CTYPE_RESPONSE_REJECTED) {
            absolute_volume_rejected_.store(true);
        }
        break;
    }

    case AVRCP_SUBEVENT_OPERATION: {
        if (size < 8 || avrcp_subevent_operation_get_avrcp_cid(packet) != avrcp_cid_.load()) break;
        const auto operation = avrcp_subevent_operation_get_operation_id(packet);
        if (operation == AVRCP_OPERATION_ID_VOLUME_UP || operation == AVRCP_OPERATION_ID_VOLUME_DOWN) {
            log_negotiation("AVRCP RX peer volume key: op=0x%02X pressed=%u local_gain=unchanged\n",
                            operation, avrcp_subevent_operation_get_button_pressed(packet));
            if (avrcp_subevent_operation_get_button_pressed(packet))
                volume_report_sequence_.fetch_add(1, std::memory_order_relaxed);
        }
        break;
    }
    case AVRCP_SUBEVENT_OPERATION_COMPLETE: {
        if (avrcp_subevent_operation_complete_get_avrcp_cid(packet) != avrcp_cid_.load()) break;
        const auto operation = avrcp_subevent_operation_complete_get_operation_id(packet);
        if (operation != AVRCP_OPERATION_ID_VOLUME_UP && operation != AVRCP_OPERATION_ID_VOLUME_DOWN) break;
        const auto response = avrcp_subevent_operation_complete_get_command_type(packet);
        const auto status = avrcp_subevent_operation_complete_get_status(packet);
        volume_command_until_ = 0;
        log_negotiation("AVRCP volume pass-through response: op=0x%02X response=0x%02X status=0x%02X\n",
                        operation, response, status);
        if (response == AVRCP_CTYPE_RESPONSE_NOT_IMPLEMENTED || response == AVRCP_CTYPE_RESPONSE_REJECTED)
            rejected_volume_steps_.fetch_or(operation == AVRCP_OPERATION_ID_VOLUME_UP ? 1u : 2u);
        break;
    }

    default:
        break;
    }
}

bool BtStackTransport::can_step_volume(bool up) const {
    if (!connected_.load() || !avrcp_cid_.load()) return false;
    const auto current = remote_volume_.load();
    if (current <= 127 && !absolute_volume_rejected_.load())
        return up ? current < 127 : current > 0;
    return !(rejected_volume_steps_.load() & (up ? 1u : 2u));
}

bool BtStackTransport::step_volume(bool up) {
    if (!can_step_volume(up)) return false;
    struct StepRequest {
        btstack_context_callback_registration_t reg{};
        unsigned epoch;
        bool up;
    };
    auto *request = new StepRequest{{}, volume_channel_epoch_.load(), up};
    request->reg.context = request;
    request->reg.callback = [](void *ctx) {
        std::unique_ptr<StepRequest> r(static_cast<StepRequest *>(ctx));
        if (!instance_ || instance_->volume_channel_epoch_.load() != r->epoch || !instance_->can_step_volume(r->up)) return;
        auto &self = *instance_;
        const auto now = GetTickCount64();
        self.pending_volume_steps_ = std::clamp(self.pending_volume_steps_ + (r->up ? 1 : -1), -26, 26);
        self.volume_steps_until_ = now + 2000;
        self.drive_volume_steps(now);
    };
    btstack_run_loop_execute_on_main_thread(&request->reg);
    return true;
}

void BtStackTransport::drive_volume_steps(uint64_t now) {
    if (!pending_volume_steps_) return;
    const bool up = pending_volume_steps_ > 0;
    if (now >= volume_steps_until_ || !can_step_volume(up)) {
        pending_volume_steps_ = 0;
        return;
    }
    if (volume_command_until_) return;
    // Prefer audio on a busy link. AVRCP and A2DP share this ACL.
    const auto handle = session_acl_handle_.load();
    const int credits = handle == HCI_CON_HANDLE_INVALID ? 0 : hci_number_free_acl_slots_for_handle(handle);
    if (!audio_timing::media_allows_volume_control(streaming_.load(), media_queue_count_.load() != 0, credits)) return;

    const auto cid = avrcp_cid_.load();
    const auto current = remote_volume_.load();
    uint8_t status;
    if (current <= 127 && !absolute_volume_rejected_.load()) {
        const auto target = std::clamp(static_cast<int>(current) + pending_volume_steps_ * 5, 0, 127);
        status = avrcp_controller_set_absolute_volume(cid, static_cast<uint8_t>(target));
        pending_volume_steps_ = 0;
        log_negotiation("AVRCP volume absolute request: current=%u target=%d status=0x%02X\n", current, target, status);
    } else {
        status = up ? avrcp_controller_volume_up(cid) : avrcp_controller_volume_down(cid);
        pending_volume_steps_ += up ? -1 : 1;
        log_negotiation("AVRCP volume relative request: up=%d status=0x%02X\n", up, status);
    }
    if (!status) volume_command_until_ = now + 2000;
}

bool BtStackTransport::set_absolute_volume(uint8_t volume) {
    if (volume > 127) volume = 127;
    if (avrcp_cid_ == 0) return false;

    /* BTstack is not thread-safe: dispatch the API call to the run-loop thread. */
    struct VolumeRequest {
        btstack_context_callback_registration_t reg;
        uint16_t cid;
        uint8_t volume;
    };
    auto *req = new VolumeRequest();
    req->cid = avrcp_cid_;
    req->volume = volume;
    req->reg.callback = [](void *ctx) {
        auto *r = static_cast<VolumeRequest *>(ctx);
        if (instance_ && instance_->avrcp_cid_.load() == r->cid) {
            const auto status = avrcp_controller_set_absolute_volume(r->cid, r->volume);
            instance_->log_negotiation("AVRCP absolute volume request: value=%u/127 rc=0x%02X\n", r->volume, status);
        }
        delete r;
    };
    req->reg.context = req;
    btstack_run_loop_execute_on_main_thread(&req->reg);

    return true;
}

void BtStackTransport::set_volume_changed_callback(std::function<void(uint8_t)> cb) {
    volume_changed_cb_ = std::move(cb);
}

/* ======================================================================== */
/* Synchronization Helpers                                                  */
/* ======================================================================== */

void BtStackTransport::signal_event(void *event_handle, bool success) {
    (void)success;
    SetEvent(static_cast<HANDLE>(event_handle));
}

void BtStackTransport::log_negotiation_at(const char *function, const char *format, ...) {
    char line[512];
    const auto prefix = std::snprintf(line, sizeof(line), "[%llu] ", static_cast<unsigned long long>(GetTickCount64()));
    va_list args;
    va_start(args, format);
    std::vsnprintf(line + prefix, sizeof(line) - prefix, format, args);
    va_end(args);
    const std::string_view message(line + prefix);
    const bool key_event = message.find("AVRCP") == 0 || message.find("ACL credit") == 0 ||
                           message.find("ACL returned") == 0 || message.find("ACL stall") == 0 ||
                           message.find("Windows endpoint volume") == 0 || message.find("Volume PCM peak") == 0 ||
                           message.find("AVDTP exchange") == 0 || message.find("AVDTP signaling released") == 0 ||
                           message.find("AVDTP reject") == 0 || message.find("AVDTP command ended") == 0 ||
                           message.find("Remote Name") == 0 || message.find("BTstack: Stream configuration wait ended") == 0 ||
                           message.find("HCI hardware error") == 0;
    const bool raw = message.find("AVDTP SetConfiguration TX") == 0 || message.find("AVDTP vendor data") == 0 ||
                     message.find("HCI event code") == 0 || message.find("AVDTP response ") == 0;
    diagnostic::event(raw ? diagnostic::Severity::Trace : key_event ? diagnostic::Severity::Info
                                                                    : diagnostic::Severity::Debug,
                      "btstack", function, message, a2dp_cid_.load(), session_acl_handle_.load(),
                      receiver_initiated() ? "incoming" : "outgoing");
    std::unique_lock<std::mutex> lock(negotiation_mutex_, std::try_to_lock);
    if (!lock || (raw && !diagnostic::tracing())) return;
    if (negotiation_log_.size() >= 256 * 1024) negotiation_log_.erase(0, 64 * 1024);
    negotiation_log_ += line;
}

std::string BtStackTransport::negotiation_log() {
    std::lock_guard<std::mutex> lock(negotiation_mutex_);
    return negotiation_log_;
}

bool BtStackTransport::wait_for_event(void *event_handle, uint32_t timeout_ms) {
    DWORD before = GetTickCount();
    HANDLE handles[2] = {static_cast<HANDLE>(event_handle), static_cast<HANDLE>(cancel_event_)};
    DWORD result = WaitForMultipleObjects(2, handles, FALSE, timeout_ms);
    DWORD elapsed = GetTickCount() - before;
    fprintf(stderr, "BTstack: wait_for_event handle=%p result=%lu elapsed=%lu ms\n",
            event_handle, result, elapsed);
    fflush(stderr);
    return (result == WAIT_OBJECT_0); /* only first handle = success */
}

buds::Status BtStackTransport::buds_status() {
    std::lock_guard<std::mutex> guard(buds_mutex_);
    auto status = buds_status_;
    status.pro_family = aap_pro_family_.load();
    if (headset_control_.load() == airpods::open && status.model == buds::Model::Unknown) {
        const auto result = pnp_result_.load();
        const headset::Pnp identity{static_cast<uint16_t>(result >> 32), static_cast<uint16_t>(result >> 16), static_cast<uint16_t>(result)};
        status.model = identity.apple_model();
    }
    return status;
}

void BtStackTransport::notify_headset_status() {
    if (headset_status_cb_) headset_status_cb_();
}

void BtStackTransport::update_airpods_readiness() {
    auto state = buds_status();
    if (!airpods::can_control_noise(state) || state.noise_ready_tick) return;
    const auto now = GetTickCount64();
    {
        std::lock_guard<std::mutex> guard(buds_mutex_);
        buds_status_.noise_ready_tick = now;
    }
    log_negotiation("AAP noise controls ready: tick=%llu channel_open_to_ready=%llu ms mode_known=%d\n",
                    static_cast<unsigned long long>(now),
                    static_cast<unsigned long long>(state.channel_open_tick ? now - state.channel_open_tick : 0),
                    state.noise_mode >= 0);
}

void BtStackTransport::log_aap_ui(uint64_t ready_tick, uint64_t report_tick) {
    const auto now = GetTickCount64();
    if (ready_tick) {
        const auto first_media = first_media_tick_.load();
        log_negotiation("AAP noise controls shown: CID=%u tick=%llu ready_to_ui=%llu ms first_media_tick=%llu\n",
                        a2dp_cid_.load(), static_cast<unsigned long long>(now),
                        static_cast<unsigned long long>(now - ready_tick), static_cast<unsigned long long>(first_media));
    }
    if (report_tick)
        log_negotiation("AAP noise mode shown: CID=%u tick=%llu report_to_ui=%llu ms\n",
                        a2dp_cid_.load(), static_cast<unsigned long long>(now),
                        static_cast<unsigned long long>(now - report_tick));
}

void BtStackTransport::close_buds() {
    buds_request_.store(0);
    buds_query_stale_ = buds_query_;
    buds_outgoing_ = 0;
    buds_deadline_ = 0;
    airpods_command_deadline_ = 0;
    buds_open_ = false;
    buds_channel_ = 0;
    buds_decoder_ = {};
    {
        std::lock_guard<std::mutex> guard(buds_mutex_);
        buds_status_ = {};
    }
    const auto cid = buds_cid_;
    buds_cid_ = 0;
    if (cid) rfcomm_disconnect(cid);
    const auto apple = airpods_cid_;
    airpods_cid_ = 0;
    if (apple) l2cap_disconnect(apple);
    notify_headset_status();
}

void BtStackTransport::buds_failed(buds::Failure failure, unsigned error) {
    fprintf(stderr, "%s control: phase=%u error=%u; audio transport remains active\n",
            headset_control_.load() == airpods::open ? "AirPods AAP" : "Buds RFCOMM",
            static_cast<unsigned>(failure), error);
    close_buds();
    {
        std::lock_guard<std::mutex> guard(buds_mutex_);
        buds_status_.unavailable = true;
        buds_status_.failure = failure;
        buds_status_.error = error;
    }
    if (failure == buds::Failure::ChannelClosed && !buds_did_retry_) buds_retry_at_ = GetTickCount64() + 1000;
    notify_headset_status();
}

void BtStackTransport::sample_media_link() {
    if (!streaming_.load()) return;
    const auto handle = session_acl_handle_.load();
    const auto *connection = hci_connection_for_handle(handle);
    if (!connection) return;
    const auto credits = hci_number_free_acl_slots_for_handle(handle);
    media_acl_free_.store(credits);
    const auto usb = ssc_winusb_take_acl_stats();
    const auto now = media_now_us();
    const auto completed = media_acl_completed_.load();
    const auto change = acl_stall_.sample(GetTickCount64(), credits, media_queue_count_.load() != 0, completed);
    if (change != acl_flow::Stall::Change::None || usb.max_us >= 8000 || usb.submit_failures ||
        usb.completion_failures || usb.event_read_errors || usb.event_rearm_errors) {
        const char *reason = change == acl_flow::Stall::Change::Entered ? "exhausted" : change == acl_flow::Stall::Change::Recovered ? "available"
                                                                                    : change == acl_flow::Stall::Change::Stalled     ? "no controller completions"
                                                                                                                                     : "USB write status";
        const auto age = last_session_acl_completion_us_ ? (now - last_session_acl_completion_us_) / 1000 : 0;
        log_negotiation("ACL credit %s: handle=0x%04X free=%d total=%u outstanding=%u HCI_completed=%llu age_ms=%llu "
                        "WinUSB_completed=%u write_max_us=%u write_errors=%u/%u interrupt_read_errors=%u rearm_errors=%u "
                        "queued_ms=%u expired=%llu full=%llu\n",
                        reason, handle, credits, controller_acl_buffers_, connection->num_packets_sent,
                        static_cast<unsigned long long>(completed), static_cast<unsigned long long>(age), usb.completed,
                        usb.max_us, usb.submit_failures, usb.completion_failures, usb.event_read_errors, usb.event_rearm_errors, media_queue_ms_.load(),
                        static_cast<unsigned long long>(media_expired_packets_.load()),
                        static_cast<unsigned long long>(media_queue_full_.load()));
    }
    if (change == acl_flow::Stall::Change::Stalled) stalled_acl_.store(handle);
}

void BtStackTransport::buds_tick(btstack_timer_source *timer) {
    auto &self = *instance_;
    btstack_run_loop_set_timer(timer, 100);
    btstack_run_loop_add_timer(timer);
    self.drive_profile_connection();
    self.drive_standby();
    if (self.inquiry_active_.load() && self.manual_inquiry_started_ && self.scan_cancel_requested_.load() &&
        !self.scan_cancel_sent_ && hci_can_send_command_packet_now()) {
        // Set before the call in case the controller emits the completion inline.
        self.scan_cancel_sent_ = true;
        if (gap_inquiry_stop() != ERROR_CODE_SUCCESS) self.scan_cancel_sent_ = false;
    }
    if (self.volume_command_until_ && GetTickCount64() >= self.volume_command_until_) {
        self.volume_command_until_ = 0;
        self.log_negotiation("AVRCP volume command timed out CID=%u\n", self.avrcp_cid_.load());
    }
    const auto now = GetTickCount64();
    if (self.avrcp_cid_ && self.volume_register_deadline_ && now >= self.volume_register_deadline_) {
        self.volume_register_deadline_ = 0;
        self.log_negotiation("AVRCP volume register timeout: CID=%u stage=%s\n", self.avrcp_cid_.load(),
                             self.volume_register_on_wire_ ? "register sent, no response" : "no register TX observed");
    }
    self.drive_volume_steps(now);
    if (self.avrcp_cid_ && self.volume_rearm_at_ && now >= self.volume_rearm_at_ && !self.volume_command_until_) {
        const auto handle = self.session_acl_handle_.load();
        const int credits = handle == HCI_CON_HANDLE_INVALID ? 0 : hci_number_free_acl_slots_for_handle(handle);
        if (audio_timing::media_allows_volume_control(self.streaming_.load(), self.media_queue_count_.load() != 0, credits)) {
            self.volume_rearm_at_ = 0;
            self.request_volume_notification(self.avrcp_cid_.load(), "media-paced rearm");
        }
    }
    self.sample_media_link();
    const auto media_wait = GetTickCount64() - self.media_can_send_requested_at_;
    if (self.streaming_.load() && self.media_queue_count_.load() && self.media_can_send_pending_ &&
        media_wait >= 100) {
        const auto *link = hci_connection_for_bd_addr_and_type(self.remote_addr_be_, BD_ADDR_TYPE_ACL);
        const auto credits = link ? hci_number_free_acl_slots_for_handle(link->con_handle) : 0;
        if (!credits || media_wait >= 200 || !self.sent_rtp_bytes_.load())
            self.log_negotiation("Media awaiting CAN_SEND_NOW: codec=%u wait=%llu ms queued=%d/%u ms MTU=%u ACL credits=%d completed=%llu\n",
                                 static_cast<unsigned>(self.selected_codec_), static_cast<unsigned long long>(media_wait),
                                 self.media_queue_count_.load(), self.media_queue_ms_.load(), self.get_media_mtu(), credits,
                                 static_cast<unsigned long long>(self.media_acl_completed_.load()));
        // This is a level request in BTstack. Re-arm the same endpoint,
        // without dequeuing media or bypassing L2CAP's credit check.
        self.media_can_send_pending_ = false;
        self.request_media_when_due();
    }
    if (self.scan_name_deadline_ && GetTickCount64() >= self.scan_name_deadline_) {
        self.scan_name_deadline_ = 0;
        self.log_negotiation("Inquiry Remote Name Request: timed out\n");
        self.signal_event(self.inquiry_event_, true);
    }
    if (self.buds_deadline_ && GetTickCount64() >= self.buds_deadline_) {
        if (!self.buds_status().valid) self.buds_failed(buds::Failure::StatusTimeout, 0);
        self.buds_deadline_ = 0;
    }
    if (self.airpods_command_deadline_ && GetTickCount64() >= self.airpods_command_deadline_) {
        self.airpods_command_deadline_ = 0;
        {
            std::lock_guard<std::mutex> guard(self.buds_mutex_);
            self.buds_status_.command_pending = false;
            self.buds_status_.command_failed = true;
            self.buds_status_.command_outcome = buds::Status::CommandOutcome::Timeout;
        }
        self.notify_headset_status();
        self.log_negotiation("AAP setting response timeout: id=0x%02X value=%u\n",
                             self.airpods_command_id_, self.airpods_command_value_);
    }
    bool page_scan;
    uint16_t abandoned_cid = 0;
    {
        std::lock_guard<std::mutex> guard(self.peer_mutex_);
        page_scan = !self.standby_peers_.empty();
        if (self.incoming_pending_ &&
            (!self.standby_peer(self.remote_addr_be_) ||
             GetTickCount64() - self.connection_tick_.load() > CONNECT_TIMEOUT_MS)) {
            self.incoming_pending_ = false;
            abandoned_cid = self.a2dp_cid_.load();
        }
    }
    if (abandoned_cid) a2dp_source_disconnect(abandoned_cid);
    if (self.hci_ready_.load() && self.standby_applied_ != page_scan) {
        self.standby_applied_ = page_scan;
        gap_connectable_control(page_scan);
        self.log_negotiation("Saved-device page scan: %s\n", page_scan ? "enabled" : "disabled");
    }
    const bool connected = self.connected_.load();
    if (self.a2dp_cid_.load()) {
        std::lock_guard<std::mutex> guard(self.remote_name_mutex_);
        const auto now = GetTickCount64();
        if (self.remote_name_.name.empty() && !self.remote_name_request_.cid &&
            self.remote_name_attempts_ < 2 && now >= self.remote_name_retry_at_) {
            const auto result = gap_remote_name_request(self.remote_addr_be_, 2, 0);
            if (!result) self.remote_name_request_ = self.remote_name_.owner;
            ++self.remote_name_attempts_;
            self.remote_name_retry_at_ = now + 5000;
            self.log_negotiation("Remote Name Request: peer=%s CID=%u attempt=%u rc=0x%02X\n",
                                 self.remote_name_.owner.address.c_str(), self.remote_name_.owner.cid, self.remote_name_attempts_, result);
        }
    }
    if (connected && self.pnp_requested_.load() && sdp_client_ready() && self.pnp_requested_.exchange(false)) {
        self.pnp_record_ = UINT16_MAX;
        self.pnp_pending_ = {};
        self.pnp_query_epoch_ = self.pnp_epoch_.load();
        const auto status = sdp_client_query_uuid16(&pnp_packet, self.remote_addr_be_, 0x1200);
        if (status) self.log_negotiation("PnP Device ID query request failed: 0x%02X\n", status);
        return;
    }
    if (!connected && !self.preserve_headset_control_.load() && self.headset_control_.exchange(0)) {
        self.close_buds();
        self.buds_retry_at_ = 0;
    }
    if (connected && self.buds_retry_at_ && GetTickCount64() >= self.buds_retry_at_) {
        self.buds_retry_at_ = 0;
        self.buds_did_retry_ = true;
        self.request_buds(self.headset_control());
    }
    const unsigned request = self.buds_request_.exchange(0);
    if (!request || !connected || !self.has_remote_addr_) return;
    if (request == airpods::open) {
        if (self.airpods_cid_) return;
        {
            std::lock_guard<std::mutex> guard(self.buds_mutex_);
            self.buds_status_ = {};
            self.buds_status_.connecting = true;
            self.buds_status_.apple = true;
        }
        self.notify_headset_status();
        self.airpods_init_step_ = 0;
        const auto rc = l2cap_create_channel(&airpods_packet, self.remote_addr_be_, airpods::psm, 1024, &self.airpods_cid_);
        self.log_negotiation("AAP L2CAP request: PSM=0x%04X local MTU=1024 rc=0x%02X\n", airpods::psm, rc);
        if (rc)
            self.buds_failed(buds::Failure::Open, rc);
        else
            self.buds_deadline_ = GetTickCount64() + 8000;
        return;
    }
    if (self.headset_control() == airpods::open) {
        const auto state = self.buds_status();
        const auto value = request & 255;
        const auto command = request >> 8;
        if (!self.airpods_cid_ || !state.valid || state.command_pending || self.airpods_init_step_ < 3 ||
            !((command == buds::noise && airpods::can_set_noise(state, value)) ||
              (value <= 1 && ((command == buds::conversation && (state.detect >= 0 || airpods::can_set_optional(state))) ||
                              (command == airpods::ear_detection && (state.ear_detection >= 0 || airpods::can_set_optional(state))) ||
                              (command == airpods::personalized_volume && (state.personalized_volume >= 0 || airpods::can_set_optional(state))))))) return;
        self.buds_outgoing_ = request;
        l2cap_request_can_send_now_event(self.airpods_cid_);
        return;
    }
    if (request == buds::open || request == buds::open_vendor) {
        if (self.buds_cid_ || self.buds_query_) return;
        self.buds_channel_ = 0;
        {
            std::lock_guard<std::mutex> guard(self.buds_mutex_);
            self.buds_status_ = {};
            self.buds_status_.connecting = true;
        }
        self.buds_query_stale_ = false;
        self.buds_query_ = true;
        self.buds_vendor_spp_ = request == buds::open_vendor;
        const auto result = self.buds_vendor_spp_
                                ? sdp_client_query_rfcomm_channel_and_name_for_uuid128(&buds_packet, self.remote_addr_be_, buds::vendor_spp_uuid)
                                : sdp_client_query_rfcomm_channel_and_name_for_service_class_uuid(&buds_packet, self.remote_addr_be_, 0x1101);
        if (result != ERROR_CODE_SUCCESS) {
            self.buds_query_ = false;
            self.buds_failed(buds::Failure::Sdp, result);
        }
        return;
    }
    if (!self.buds_open_ || !self.buds_status().valid) return;
    const auto value = request & 255;
    switch (request >> 8) {
    case buds::equalizer:
        if (value > 5) return;
        break;
    case buds::noise:
        if (value > 2) return;
        break;
    case buds::touch_lock:
        if (value > 1 || self.buds_vendor_spp_) return;
        break;
    case buds::conversation:
        if (value > 1 || self.buds_status().detect < 0) return;
        break;
    default:
        return;
    }
    self.buds_outgoing_ = request;
    if (rfcomm_request_can_send_now_event(self.buds_cid_)) self.buds_outgoing_ = 0;
}

void BtStackTransport::buds_packet(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    auto &self = *instance_;
    if (type == RFCOMM_DATA_PACKET && self.buds_open_ && channel == self.buds_cid_) {
        bool decoded = false;
        self.buds_decoder_.append(packet, size, [&self, &decoded](uint8_t id, const uint8_t *data, size_t length) {
            decoded = true;
            std::lock_guard<std::mutex> guard(self.buds_mutex_);
            auto &status = self.buds_status_;
            if (id == buds::extended_status) buds::parse_status(data, length, status, self.buds_vendor_spp_);
            if (!status.valid) return;
            if (id == 96 && length >= 7) {
                status.left = data[1] <= 100 ? data[1] : -1;
                status.right = data[2] <= 100 ? data[2] : -1;
                status.battery_case = data[6] <= 100 ? data[6] : -1;
            }
            if (id == buds::noise_update && length && data[0] <= 2) status.noise_mode = data[0];
            if (id != 66 || length < 2) return;
            if (data[0] == buds::equalizer && data[1] <= 5) status.eq = data[1];
            if (data[0] == buds::noise && data[1] <= 2) status.noise_mode = data[1];
            if (!self.buds_vendor_spp_ && data[0] == buds::touch_lock && data[1] <= 1) status.touch = data[1];
            if (!self.buds_vendor_spp_ && data[0] == buds::conversation && data[1] <= 1) status.detect = data[1];
        });
        if (decoded) self.notify_headset_status();
        return;
    }
    if (type != HCI_EVENT_PACKET || !size) return;
    switch (hci_event_packet_get_type(packet)) {
    case SDP_EVENT_QUERY_RFCOMM_SERVICE:
        if (self.buds_query_ && !self.buds_query_stale_ && !self.buds_channel_)
            self.buds_channel_ = sdp_event_query_rfcomm_service_get_rfcomm_channel(packet);
        break;
    case SDP_EVENT_QUERY_COMPLETE: {
        self.buds_query_ = false;
        if (self.buds_query_stale_) break;
        if (!self.connected_.load() || !self.buds_channel_) {
            if (self.connected_.load() && !self.buds_cid_) self.buds_failed(buds::Failure::ServiceAbsent, 0);
            break;
        }
        const auto status = sdp_event_query_complete_get_status(packet);
        if (status) {
            self.buds_failed(buds::Failure::Sdp, status);
            break;
        }
        const auto result = rfcomm_create_channel(&buds_packet, self.remote_addr_be_, self.buds_channel_, &self.buds_cid_);
        if (result)
            self.buds_failed(buds::Failure::Open, result);
        else
            self.buds_deadline_ = GetTickCount64() + 8000;
        break;
    }
    case RFCOMM_EVENT_CHANNEL_OPENED: {
        if (rfcomm_event_channel_opened_get_rfcomm_cid(packet) != self.buds_cid_) break;
        const auto status = rfcomm_event_channel_opened_get_status(packet);
        if (status) {
            self.buds_cid_ = 0;
            self.buds_failed(buds::Failure::Open, status);
        } else
            self.buds_open_ = true;
        break;
    }
    case RFCOMM_EVENT_CHANNEL_CLOSED:
        if (rfcomm_event_channel_closed_get_rfcomm_cid(packet) == self.buds_cid_) {
            self.buds_cid_ = 0;
            self.buds_failed(buds::Failure::ChannelClosed, 0);
        }
        break;
    case RFCOMM_EVENT_CAN_SEND_NOW:
        if (self.buds_open_ && self.buds_outgoing_ &&
            rfcomm_event_can_send_now_get_rfcomm_cid(packet) == self.buds_cid_) {
            auto frame = buds::command(self.buds_outgoing_ >> 8, self.buds_outgoing_ & 255);
            self.buds_outgoing_ = 0;
            rfcomm_send(self.buds_cid_, frame.data(), static_cast<uint16_t>(frame.size()));
        }
        break;
    }
}

std::string BtStackTransport::remote_name(const std::string &address) {
    std::lock_guard<std::mutex> guard(remote_name_mutex_);
    return connected_.load() ? remote_name_.read(address, a2dp_cid_.load()) : std::string{};
}

headset::Pnp BtStackTransport::request_headset_identity() {
    if (!connected_.load()) return {};
    pnp_requested_.store(true);
    const auto result = pnp_result_.load();
    return {static_cast<uint16_t>(result >> 32), static_cast<uint16_t>(result >> 16), static_cast<uint16_t>(result)};
}

void BtStackTransport::pnp_packet(uint8_t type, uint16_t, uint8_t *packet, uint16_t size) {
    auto &self = *instance_;
    if (type != HCI_EVENT_PACKET || !size || self.pnp_query_epoch_ != self.pnp_epoch_.load()) return;
    switch (hci_event_packet_get_type(packet)) {
    case SDP_EVENT_QUERY_ATTRIBUTE_BYTE: {
        const auto id = sdp_event_query_attribute_byte_get_attribute_id(packet);
        if (id != 0x0201 && id != 0x0202 && id != 0x0205) break;
        const auto record = sdp_event_query_attribute_byte_get_record_id(packet);
        if (self.pnp_record_ == UINT16_MAX) self.pnp_record_ = record;
        if (self.pnp_record_ != record || sdp_event_query_attribute_byte_get_attribute_length(packet) != 3) break;
        const auto offset = sdp_event_query_attribute_byte_get_data_offset(packet);
        if (offset >= 3) break;
        self.pnp_value_[offset] = sdp_event_query_attribute_byte_get_data(packet);
        if (offset != 2 || self.pnp_value_[0] != 0x09) break;
        const auto value = static_cast<uint16_t>((self.pnp_value_[1] << 8) | self.pnp_value_[2]);
        if (id == 0x0201) self.pnp_pending_.vendor = value;
        if (id == 0x0202) self.pnp_pending_.product = value;
        if (id == 0x0205) self.pnp_pending_.source = value;
        break;
    }
    case SDP_EVENT_QUERY_COMPLETE:
        if (!sdp_event_query_complete_get_status(packet)) {
            const auto &id = self.pnp_pending_;
            self.pnp_result_.store((uint64_t{id.vendor} << 32) | (uint64_t{id.product} << 16) | id.source);
            if (id.apple() && !self.headset_control()) self.select_headset_control(airpods::open);
            self.log_negotiation("PnP Device ID: source=%u vendor=0x%04X product=0x%04X\n", id.source, id.vendor, id.product);
            self.update_airpods_readiness();
            self.notify_headset_status();
        }
        break;
    default:
        break;
    }
}

void BtStackTransport::airpods_packet(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    auto &self = *instance_;
    if (!self.airpods_cid_) return;
    if (type == L2CAP_DATA_PACKET && channel == self.airpods_cid_) {
        bool parsed;
        {
            std::lock_guard<std::mutex> guard(self.buds_mutex_);
            const bool had_battery = self.buds_status_.battery_received;
            const bool had_wear = self.buds_status_.wear_received;
            parsed = airpods::update(packet, size, self.buds_status_);
            const auto tick = static_cast<unsigned long long>(GetTickCount64());
            if (!had_battery && self.buds_status_.battery_received) self.log_negotiation("AAP first battery report: tick=%llu\n", tick);
            if (!had_wear && self.buds_status_.wear_received) self.log_negotiation("AAP first wear report: tick=%llu\n", tick);
            if (parsed && size >= 8 && packet[4] == 9 && packet[6] == airpods::listening_mode) {
                self.buds_status_.noise_report_tick = tick;
                self.log_negotiation("AAP noise mode report: mode=%u tick=%llu\n", packet[7], tick);
            }
            self.log_negotiation("AAP RX: opcode=0x%02X bytes=%u parsed=%d tick=%llu\n", size > 4 ? packet[4] : 0, size, parsed, tick);
            if (parsed && self.airpods_command_deadline_ &&
                size >= 8 && packet[4] == 9 && packet[6] == self.airpods_command_id_) {
                const bool matched = packet[7] == self.airpods_command_value_;
                // Keep the proven listening-mode behavior: an interim mode
                // notification must not end confirmation of a selection.
                if (matched || self.airpods_command_id_ != airpods::listening_mode) {
                    self.airpods_command_deadline_ = 0;
                    self.buds_status_.command_pending = false;
                    self.buds_status_.command_failed = !matched;
                    self.buds_status_.command_outcome = matched ? buds::Status::CommandOutcome::None : buds::Status::CommandOutcome::DifferentValue;
                    self.log_negotiation("AAP setting status: id=0x%02X requested=%u reported=%u\n",
                                         packet[6], self.airpods_command_value_, packet[7]);
                }
            }
        }
        if (parsed) {
            self.update_airpods_readiness();
            self.notify_headset_status();
        }
        return;
    }
    if (type != HCI_EVENT_PACKET || !size) return;
    const auto cid = self.airpods_cid_;
    switch (hci_event_packet_get_type(packet)) {
    case L2CAP_EVENT_CHANNEL_OPENED: {
        if (l2cap_event_channel_opened_get_local_cid(packet) != cid) break;
        const auto status = l2cap_event_channel_opened_get_status(packet);
        const auto now = GetTickCount64();
        self.log_negotiation("AAP L2CAP opened: status=0x%02X cid=0x%04X tick=%llu\n", status, cid,
                             static_cast<unsigned long long>(now));
        if (!status) {
            {
                std::lock_guard<std::mutex> guard(self.buds_mutex_);
                self.buds_status_.channel_open_tick = now;
            }
            self.notify_headset_status();
            l2cap_request_can_send_now_event(cid);
        } else {
            self.airpods_cid_ = 0;
            self.buds_failed(buds::Failure::Open, status);
        }
        break;
    }
    case L2CAP_EVENT_CHANNEL_CLOSED:
        if (l2cap_event_channel_closed_get_local_cid(packet) == cid) {
            self.airpods_cid_ = 0;
            self.buds_failed(buds::Failure::ChannelClosed, 0);
        }
        break;
    case L2CAP_EVENT_CAN_SEND_NOW: {
        if (l2cap_event_can_send_now_get_local_cid(packet) != cid) break;
        const auto send = [cid](const auto &bytes) {
            return l2cap_send(cid, const_cast<uint8_t *>(bytes), sizeof(bytes));
        };
        if (self.airpods_init_step_ < 3) {
            const auto step = self.airpods_init_step_++;
            const auto result = step == 0 ? send(airpods::handshake) : step == 1 ? send(airpods::features)
                                                                                 : send(airpods::notifications);
            self.log_negotiation("AAP init: step=%u rc=0x%02X tick=%llu\n", step + 1, result,
                                 static_cast<unsigned long long>(GetTickCount64()));
            if (step == 2 && !result)
                self.log_negotiation("AAP subscribed to listening mode, battery and wear notifications\n");
            if (result)
                self.buds_failed(buds::Failure::Open, result);
            else if (self.airpods_init_step_ < 3)
                l2cap_request_can_send_now_event(cid);
            else {
                {
                    std::lock_guard<std::mutex> guard(self.buds_mutex_);
                    self.buds_status_.control_initialized = true;
                }
                self.update_airpods_readiness();
                self.notify_headset_status();
            }
        } else if (self.buds_outgoing_) {
            const auto request = self.buds_outgoing_;
            self.buds_outgoing_ = 0;
            const auto id = static_cast<uint8_t>(request >> 8);
            const auto value = request & 255;
            self.airpods_command_id_ = id == buds::noise ? airpods::listening_mode : id == buds::conversation ? airpods::conversation
                                                                                                              : id;
            self.airpods_command_value_ = static_cast<uint8_t>(id == buds::noise ? value + 1 : (value ? 1 : 2));
            auto command = airpods::setting(self.airpods_command_id_, self.airpods_command_value_);
            const auto result = l2cap_send(cid, command.data(), static_cast<uint16_t>(command.size()));
            self.airpods_command_deadline_ = result ? 0 : GetTickCount64() + 3500;
            {
                std::lock_guard<std::mutex> guard(self.buds_mutex_);
                self.buds_status_.command_pending = !result;
                self.buds_status_.command_failed = result != 0;
                self.buds_status_.command_outcome = result ? buds::Status::CommandOutcome::SendError : buds::Status::CommandOutcome::None;
            }
            self.notify_headset_status();
            self.log_negotiation("AAP setting request: id=0x%02X value=%u transport=0x%02X\n",
                                 self.airpods_command_id_, self.airpods_command_value_, result);
        }
        break;
    }
    default:
        break;
    }
}
