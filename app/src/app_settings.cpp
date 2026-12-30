/*
 * Application Settings - JSON-based persistent configuration
 * SPDX-License-Identifier: MIT
 */

#include "app_settings.h"
#include "config_path.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <string>

using json = nlohmann::json;

std::string AppSettings::get_settings_path() const {
    return get_config_dir() + "\\settings.json";
}

void AppSettings::load() {
    if (is_portable()) {
        ssc_experimental_native = true;
        a760_auto_init = true;
    }
    std::ifstream ifs(get_settings_path());
    if (!ifs.is_open())
        return;

    json j;
    try {
        ifs >> j;
    } catch (const json::parse_error &) {
        return;
    }

    /* General */
    language = j.value("language", language);
    theme = j.value("theme", theme);
    diagnostic_level = std::clamp(j.value("diagnostic_level", 0), 0, 2);

    /* Startup */
    start_with_windows = j.value("start_with_windows", start_with_windows);
    start_minimized = j.value("start_minimized", start_minimized);
    minimize_to_tray = j.value("minimize_to_tray", minimize_to_tray);
    // Preserve the previous explicit opt-out. A legacy opt-in now uses Smart.
    auto_connect_mode = std::clamp(j.value("auto_connect_mode",
                                           j.value("auto_connect_on_start", true) ? 0 : 2),
                                   0, 2);
    try {
        auto_connect_devices = j.value("auto_connect_devices", auto_connect_devices);
    } catch (const json::exception &) {
        auto_connect_devices.clear();
    }

    /* Appearance */
    if (auto it = j.find("winui_theme"); it != j.end() && it->is_string())
        winui_theme = it->get<std::string>();
    mica_enabled = j.value("mica_enabled", mica_enabled);
    reduce_motion = j.value("reduce_motion", reduce_motion);

    try {
        device_equalizers = j.value("device_equalizers", device_equalizers);
        // Old settings could save an automatic default without recording intent.
        // Preserve ambiguous stored Auto until the owner confirms or changes it.
        equalizer_protection = j.value("equalizer_protection", 1);
        equalizer_protection_confirmed = j.value("equalizer_protection_confirmed", equalizer_protection != 0);
        equalizer_compensation = j.value("equalizer_compensation", false);
        equalizer_presets = j.value("equalizer_presets", equalizer_presets);
    } catch (const json::exception &) {
        device_equalizers.clear();
        equalizer_presets.clear();
    }
    try {
        device_audio = j.value("device_audio", device_audio);
        device_volume_boost = j.value("device_volume_boost", device_volume_boost);
    } catch (const json::exception &) {
        device_audio.clear();
    }
    try {
        device_playback_volume = j.value("device_playback_volume", device_playback_volume);
    } catch (const json::exception &) {
        device_playback_volume.clear();
    }
    first_run_done = j.value("first_run_done", first_run_done);
    ssc_experimental_native = j.value("ssc_experimental_native", ssc_experimental_native);
    ssc_native = j.value("ssc_native", ssc_native);
    auto_mute_output = j.value("auto_mute_output", auto_mute_output);
    playback_volume_percent = j.value("playback_volume_percent", playback_volume_percent);
    audio_buffer_preset = j.value("audio_buffer_preset", audio_buffer_preset);
    audio_buffer_ms = j.value("audio_buffer_ms", audio_buffer_ms);
    try {
        device_buffers = j.value("device_buffers", device_buffers);
    } catch (const json::exception &) {
        device_buffers.clear();
    }
    a760_auto_init = j.value("a760_auto_init", a760_auto_init);

    /* Debug */
    debug_mode = j.value("debug_mode", debug_mode);
    ssc_bitrate_mode = j.value("ssc_bitrate_mode", ssc_bitrate_mode);
    ssc_experimental_bitrate = j.value("ssc_experimental_bitrate", ssc_experimental_bitrate);
    capture_ssc_probe = j.value("capture_ssc_probe", capture_ssc_probe);

    /* Bluetooth adapter */
    bt_chip_pid = static_cast<uint16_t>(j.value("bt_chip_pid", static_cast<int>(bt_chip_pid)));
    bt_chip_fw_stem = j.value("bt_chip_fw_stem", bt_chip_fw_stem);

    /* Window state */
    last_profile = j.value("last_profile", last_profile);

    /* Last device */
    last_device_mac = j.value("last_device_mac", last_device_mac);
    last_device_name = j.value("last_device_name", last_device_name);
    sm_r190_addresses = j.value("sm_r190_addresses", sm_r190_addresses);
}

void AppSettings::save() const {
    json j;

    /* General */
    j["language"] = language;
    j["theme"] = theme;

    /* Startup */
    j["start_with_windows"] = start_with_windows;
    j["start_minimized"] = start_minimized;
    j["minimize_to_tray"] = minimize_to_tray;
    j["auto_connect_mode"] = auto_connect_mode;
    j["auto_connect_devices"] = auto_connect_devices;
    j["auto_connect_on_start"] = auto_connect_mode != 2; // readable by older releases

    /* Appearance */
    j["diagnostic_level"] = diagnostic_level;
    j["winui_theme"] = winui_theme;
    j["mica_enabled"] = mica_enabled;
    j["reduce_motion"] = reduce_motion;

    j["device_equalizers"] = device_equalizers;
    j["equalizer_protection"] = equalizer_protection;
    j["equalizer_protection_confirmed"] = equalizer_protection_confirmed;
    j["equalizer_compensation"] = equalizer_compensation;
    j["equalizer_presets"] = equalizer_presets;
    j["device_audio"] = device_audio;
    j["device_volume_boost"] = device_volume_boost;
    j["device_playback_volume"] = device_playback_volume;
    j["first_run_done"] = first_run_done;
    j["ssc_experimental_native"] = ssc_experimental_native;
    j["ssc_native"] = ssc_native;
    j["auto_mute_output"] = auto_mute_output;
    j["playback_volume_percent"] = playback_volume_percent;
    j["audio_buffer_preset"] = audio_buffer_preset;
    j["audio_buffer_ms"] = audio_buffer_ms;
    j["device_buffers"] = device_buffers;
    j["a760_auto_init"] = a760_auto_init;

    /* Debug */
    j["debug_mode"] = debug_mode;
    j["ssc_bitrate_mode"] = ssc_bitrate_mode;
    j["ssc_experimental_bitrate"] = ssc_experimental_bitrate;
    j["capture_ssc_probe"] = capture_ssc_probe;

    /* Bluetooth adapter */
    j["bt_chip_pid"] = static_cast<int>(bt_chip_pid);
    j["bt_chip_fw_stem"] = bt_chip_fw_stem;

    /* Window state */
    j["last_profile"] = last_profile;

    /* Last device */
    j["last_device_mac"] = last_device_mac;
    j["last_device_name"] = last_device_name;
    j["sm_r190_addresses"] = sm_r190_addresses;

    std::ofstream ofs(get_settings_path());
    if (ofs.is_open())
        ofs << j.dump(2) << std::endl;
}
