/*
 * Application Settings - JSON-based persistent configuration
 * SPDX-License-Identifier: MIT
 */

#ifndef APP_SETTINGS_H
#define APP_SETTINGS_H

#include <string>
#include <array>
#include <map>
#include <vector>
#include <cstdint>

class AppSettings {
public:
    /* Load settings from %APPDATA%\A2DPWB\settings.json */
    bool ssc_native = false;
    bool ssc_experimental_native = false;
    bool auto_mute_output = true;
    uint32_t playback_volume_percent = 100;
    std::map<std::string, int> device_volume_boost;
    std::map<std::string, uint32_t> device_playback_volume;
    int audio_buffer_preset = -1; // infer preset from legacy settings
    uint32_t audio_buffer_ms = 40;
    // Values: enabled, preamp, then ten band gains.
    using EqualizerValues = std::array<int, 12>;
    int equalizer_protection = 1;
    bool equalizer_protection_confirmed = true;
    bool equalizer_compensation = false;
    std::map<std::string, EqualizerValues> device_equalizers;
    std::map<std::string, EqualizerValues> equalizer_presets;
    // Codec, quality, rate, PCM bits, SSC mode, manual SSC bitrate.
    using DeviceAudioValues = std::array<int, 6>;
    std::map<std::string, DeviceAudioValues> device_audio;
    std::map<std::string, uint32_t> device_buffers;
    bool first_run_done = false;
    bool a760_auto_init = false;
    void load();

    /* Save current settings to disk */
    void save() const;

    /* General */
    std::string language = "en";
    std::string theme = "dark";

    /* Startup */
    bool start_with_windows = false;
    bool start_minimized = false;
    bool minimize_to_tray = true;
    int auto_connect_mode = 0;                       // Smart, last only, off
    std::map<std::string, int> auto_connect_devices; // -1 blocked, 0 normal, 1 preferred

    /* Appearance (PLAN_UX_DESIGN Faz 3)
     * mica_enabled: translucent Mica backdrop. When false the window keeps the
     *   default opaque background, which is also the fallback on systems that
     *   do not support Mica or when the user turned transparency effects off.
     * reduce_motion: skip optional motion. The app has no decorative animation
     *   today, so this only guards future additions and is a hard opt-out from
     *   any transition we might add. */
    std::string winui_theme = "system";
    bool mica_enabled = true;
    bool reduce_motion = false;

    /* Debug */
    bool debug_mode = false;
    int diagnostic_level = 0;
    int ssc_bitrate_mode = 0;
    bool ssc_experimental_bitrate = false;
    bool capture_ssc_probe = false;

    /* Bluetooth adapter — Realtek chip type for firmware loading.
     * 0 = auto (works for VID=0x0BDA adapters).
     * Nonzero = specific Realtek PID (e.g. 0x8771 for RTL8761BU).
     * Required for OEM adapters (TP-Link, ASUS, etc.) where VID != 0x0BDA. */
    uint16_t bt_chip_pid = 0;

    /* Firmware stem for chips not in chip_db (pid==0 but firmware files present).
     * e.g. "rtl8761bu" → looks for rtl8761bu_fw.bin + rtl8761bu_config.bin. */
    std::string bt_chip_fw_stem;

    /* Window state */
    std::string last_profile;

    /* Last device used (for "Reconnect Last" / auto-connect on start) */
    std::string last_device_mac;
    std::string last_device_name;
    std::vector<std::string> sm_r190_addresses;

private:
    std::string get_settings_path() const;
};

#endif /* APP_SETTINGS_H */
