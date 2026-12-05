/*
 * Config path utility
 *
 * SPDX-License-Identifier: MIT
 */

#include "config_path.h"
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <windows.h>

namespace {
std::filesystem::path portable_root() {
    wchar_t path[32768];
    const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return {};
    const auto root = std::filesystem::path(path).parent_path();
    const DWORD attributes = GetFileAttributesW((root / L"Portable.mode").c_str());
    return (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY))
               ? root
               : std::filesystem::path{};
}
} // namespace

bool is_portable() {
    static const bool enabled = !portable_root().empty();
    return enabled;
}

std::string get_config_dir() {
    if (is_portable()) {
        static const std::string path = [] {
            const auto directory = portable_root() / L"Data";
            if (!directory.is_absolute()) throw std::runtime_error("Portable directory unavailable");
            // Core persistence and BTstack still use narrow Windows file APIs.
            const auto narrow = directory.string();
            if (std::filesystem::path(narrow) != directory)
                throw std::runtime_error("Portable path cannot be represented in the Windows code page");
            std::filesystem::create_directories(directory);
            return narrow;
        }();
        return path;
    }

    char *appdata = nullptr;
    size_t len = 0;
    if (_dupenv_s(&appdata, &len, "APPDATA") != 0 || !appdata)
        return ".";
    std::string base(appdata);
    free(appdata);

    std::string dir = base + "\\A2DPWB";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}
