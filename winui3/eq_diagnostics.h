// SPDX-License-Identifier: MIT
#pragma once
#include "config_path.h"
#include <filesystem>
#include <fstream>
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

namespace eq_diagnostics {
inline std::filesystem::path directory;
inline std::wstring dumpPath;
inline void log(const char* phase, unsigned long code = 0, const char* message = "") noexcept {
    try {
        if (directory.empty()) return;
        SYSTEMTIME utc{};
        GetSystemTime(&utc);
        std::ofstream file(directory / L"eq-diagnostics.log", std::ios::app);
        file << utc.wYear << '-' << utc.wMonth << '-' << utc.wDay << ' '
             << utc.wHour << ':' << utc.wMinute << ':' << utc.wSecond
             << " UTC pid=" << GetCurrentProcessId() << ' ' << phase;
        if (code) file << " code=0x" << std::hex << code;
        if (*message) file << ' ' << message;
        file << std::endl;
    } catch (...) {}
}
inline LONG WINAPI dump(EXCEPTION_POINTERS* pointers) {
    if (dumpPath.empty()) return EXCEPTION_CONTINUE_SEARCH;
    const auto file = CreateFileW(dumpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), pointers, FALSE};
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file, MiniDumpNormal, &info, nullptr, nullptr);
        CloseHandle(file);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
inline void initialize() noexcept {
    try {
        directory = std::filesystem::path(get_config_dir());
        if (is_portable()) directory /= L"logs";
        std::filesystem::create_directories(directory);
        dumpPath = (directory / L"SSCOnWindows-crash.dmp").wstring();
        SetUnhandledExceptionFilter(dump);
        log(std::filesystem::exists(dumpPath) ? "startup: previous crash dump present" : "startup");
    } catch (...) {}
}
inline void current_exception(const char* phase) noexcept {
    try { throw; }
    catch (const winrt::hresult_error& e) { log(phase, static_cast<unsigned long>(e.code().value), winrt::to_string(e.message()).c_str()); }
    catch (const std::exception& e) { log(phase, 0, e.what()); }
    catch (...) { log(phase, 0, "unknown exception"); }
}
}
