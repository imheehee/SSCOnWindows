// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace diagnostic {
enum class Level { Info,
                   Detail,
                   Protocol };
enum class Severity { Info,
                      Warning,
                      Error,
                      Debug,
                      Trace };
enum class Scope { All,
                   Failure,
                   Session };

void set_level(Level level);
bool tracing();
void session(uint64_t generation, std::string address, std::string name, std::string origin);
void event(Severity severity, const char *module, const char *function, std::string_view message,
           uint16_t cid = 0, uint16_t handle = 0xffff, const char *direction = "") noexcept;
void state(uint64_t generation, int previous, int next, std::string_view message, bool failed) noexcept;
void name(std::string_view address, std::string_view old_name, std::string_view new_name, const char *source) noexcept;
void audio(std::string_view csv_values) noexcept;
void capability(std::string_view address, std::string_view json_values) noexcept;
bool save_zip(const std::filesystem::path &path, Scope scope, bool named, const std::string &safe_settings);
} // namespace diagnostic
