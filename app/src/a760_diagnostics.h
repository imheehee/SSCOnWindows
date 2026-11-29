// SPDX-License-Identifier: MIT
#pragma once

#include "a760_firmware.h"

#include <cstdint>
#include <string>
#include <vector>

inline constexpr uint16_t A760_VID = 0x0BDA;
inline constexpr uint16_t A760_PID = 0xA760;
inline constexpr uint16_t A760_REV = 0x0200;

// Reads HCI and Realtek ROM versions from a single, exact WinUSB device.
std::string diagnose_a760(bool korean = false);

enum class A760FirmwareState { Unknown,
                               Cold,
                               Patched };
A760FirmwareState probe_a760_firmware(const std::string &path, std::string &report, bool verify_rom = false);

// Runs before BTstack submits async reads on the same exclusive WinUSB handle.
bool initialize_a760_ram(void *device, void *usb, uint8_t event_pipe,
                         const std::vector<uint8_t> &payload, std::string &report);
