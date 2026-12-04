// SPDX-License-Identifier: MIT
#include "diagnostics.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <ctime>
#include <cstdio>
#include <deque>
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <regex>
#include <sstream>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

#ifndef SSC_SOURCE_REVISION
#define SSC_SOURCE_REVISION "unknown"
#endif

namespace diagnostic {
namespace {
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono;
struct Context {
    uint64_t id = 0;
    std::string address, name, origin;
};
struct Record {
    Context context;
    int64_t elapsed, unix_ms;
    Severity severity;
    std::string module, function, message;
    uint16_t cid, handle;
    std::string direction;
};
constexpr size_t limit = 4096;
const auto started = Clock::now();
std::mutex mutex;
std::atomic<Level> current_level{Level::Info};
std::atomic<uint64_t> dropped{0}, export_id{0};
Context current;
std::deque<Record> journal, failure;
int64_t last_failure = -11000;
std::map<std::string, std::string> names, capabilities;

int64_t elapsed_ms() {
    return duration_cast<milliseconds>(Clock::now() - started).count();
}

const char *label(Severity level) {
    constexpr const char *labels[]{"INFO", "WARNING", "ERROR", "DEBUG", "TRACE"};
    return labels[static_cast<unsigned>(level)];
}

void record(Severity severity, const char *module, const char *function, std::string_view message,
            uint16_t cid, uint16_t handle, const char *direction) {
    const auto now = elapsed_ms();
    Record entry{current, now, duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count(),
                 severity, module, function, std::string(message.substr(0, 2048)), cid, handle, direction};
    const auto peer = message.find("peer=");
    if (module == std::string_view("btstack") && peer != std::string_view::npos && message.size() >= peer + 22) {
        const auto address = message.substr(peer + 5, 17);
        if (address[2] == ':' && address[5] == ':' && address[8] == ':' &&
            address[11] == ':' && address[14] == ':' && address != entry.context.address)
            entry.context = {0, std::string(address), {}, {}};
    }
    if (journal.size() >= limit) journal.pop_front();
    journal.push_back(entry);
    if (severity == Severity::Error) {
        last_failure = now;
        failure.clear();
        for (const auto &item : journal)
            if (item.elapsed >= now - 30000) failure.push_back(item);
    } else if (now <= last_failure + 10000) {
        if (failure.size() >= limit) failure.pop_front();
        failure.push_back(std::move(entry));
    }
}

std::string iso_time(int64_t timestamp) {
    const auto seconds = static_cast<std::time_t>(timestamp / 1000);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    std::ostringstream out;
    out << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.' << std::setw(3) << std::setfill('0') << timestamp % 1000 << 'Z';
    return out.str();
}

// ZIP store method. The bounded text entries fit in classic ZIP without ZIP64.
bool write_zip(const std::filesystem::path &path, const std::vector<std::pair<std::string, std::string>> &files) {
    const auto temporary = std::filesystem::path(path).concat(".partial-" + std::to_string(++export_id));
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    const auto word = [&](uint32_t value, unsigned bytes) {
        while (bytes--) {
            out.put(static_cast<char>(value & 255));
            value >>= 8;
        }
    };
    struct Entry {
        uint32_t crc, size, offset;
    };
    std::vector<Entry> entries;
    for (const auto &[name, bytes] : files) {
        uint32_t crc = ~0u;
        for (const unsigned char ch : bytes) {
            crc ^= ch;
            for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
        const auto size = static_cast<uint32_t>(bytes.size());
        entries.push_back({~crc, size, static_cast<uint32_t>(out.tellp())});
        word(0x04034b50, 4);
        word(20, 2);
        word(0, 4);
        word(0x00210000, 4);
        word(~crc, 4);
        word(size, 4);
        word(size, 4);
        word(static_cast<uint32_t>(name.size()), 2);
        word(0, 2);
        out << name << bytes;
    }
    const auto central = static_cast<uint32_t>(out.tellp());
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto &[crc, size, offset] = entries[i];
        const auto &name = files[i].first;
        word(0x02014b50, 4);
        word(20, 2);
        word(20, 2);
        word(0, 4);
        word(0x00210000, 4);
        word(crc, 4);
        word(size, 4);
        word(size, 4);
        word(static_cast<uint32_t>(name.size()), 2);
        word(0, 4);
        word(0, 4);
        word(0, 4);
        word(offset, 4);
        out << name;
    }
    const auto count = static_cast<uint32_t>(entries.size());
    const auto length = static_cast<uint32_t>(out.tellp()) - central;
    word(0x06054b50, 4);
    word(0, 4);
    word(count, 2);
    word(count, 2);
    word(length, 4);
    word(central, 4);
    word(0, 2);
    out.close();
    std::error_code error;
    if (out) {
#ifdef _WIN32
        if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
#else
        std::filesystem::rename(temporary, path, error);
        if (!error) return true;
#endif
    }
    std::filesystem::remove(temporary, error);
    return false;
}

std::string dump(const Json &json, int indent = -1) {
    return json.dump(indent, ' ', false, Json::error_handler_t::replace);
}
} // namespace

void set_level(Level value) {
    current_level.store(value);
}
bool tracing() {
    return current_level.load() == Level::Protocol;
}

void session(uint64_t generation, std::string address, std::string name, std::string origin) {
    std::lock_guard<std::mutex> guard(mutex);
    current = {generation, std::move(address), std::move(name), std::move(origin)};
    if (!current.name.empty() && (names.size() < 256 || names.count(current.address))) names[current.address] = current.name;
}

void event(Severity severity, const char *module, const char *function, std::string_view message,
           uint16_t cid, uint16_t handle, const char *direction) noexcept {
    if (severity == Severity::Trace && !tracing()) return;
    try {
        std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
        if (!guard) {
            ++dropped;
            return;
        }
        record(severity, module, function, message, cid, handle, direction);
    } catch (...) { ++dropped; }
}

void state(uint64_t generation, int previous, int next, std::string_view message, bool failed) noexcept {
    char values[96];
    snprintf(values, sizeof(values), "session=%llu previous=%d next=%d ", static_cast<unsigned long long>(generation), previous, next);
    try {
        event(failed ? Severity::Error : Severity::Info, "service", "notify_state", std::string(values) + std::string(message));
    } catch (...) { ++dropped; }
}

void name(std::string_view address, std::string_view old_name, std::string_view new_name, const char *source) noexcept {
    try {
        std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
        if (!guard) {
            ++dropped;
            return;
        }
        if (names.size() >= 256 && !names.count(std::string(address))) names.erase(names.begin());
        names[std::string(address)] = std::string(new_name);
        if (current.address == address) current.name = new_name;
        if (old_name != new_name) {
            const auto message = "peer=" + std::string(address) + " old_name=" + std::string(old_name) +
                                 " new_name=" + std::string(new_name) + " source=" + source;
            record(Severity::Debug, "devices", "name_update", message, 0, 0xffff, "");
        }
    } catch (...) { ++dropped; }
}

void audio(std::string_view values) noexcept {
    event(Severity::Debug, "audio", "summary", values);
}

void capability(std::string_view address, std::string_view values) noexcept {
    try {
        std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
        if (!guard) {
            ++dropped;
            return;
        }
        if (capabilities.size() >= 256 && !capabilities.count(std::string(address))) capabilities.erase(capabilities.begin());
        capabilities[std::string(address)] = std::string(values);
        record(Severity::Debug, "codecs", "discovery_complete", values, 0, 0xffff, "");
    } catch (...) { ++dropped; }
}

bool save_zip(const std::filesystem::path &path, Scope scope, bool named, const std::string &safe_settings) {
    std::deque<Record> records;
    Context context;
    std::map<std::string, std::string> peers, codec_caps;
    int64_t captured_failure;
    {
        std::lock_guard<std::mutex> guard(mutex);
        context = current;
        peers = names;
        codec_caps = capabilities;
        captured_failure = last_failure;
        records = scope == Scope::Failure ? failure : journal;
    }
    const std::regex mac_pattern("([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}");
    std::map<std::string, std::string> aliases;
    const auto peer_label = [&](const std::string &address) {
        if (named || address.empty()) return address;
        auto key = address;
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return aliases.try_emplace(key, "peer-" + std::to_string(aliases.size() + 1)).first->second;
    };
    const auto hide_addresses = [&](const std::string &message) {
        if (named) return message;
        std::string result;
        size_t cursor = 0;
        for (std::sregex_iterator it(message.begin(), message.end(), mac_pattern), end; it != end; ++it) {
            result += message.substr(cursor, it->position() - cursor) + peer_label(it->str());
            cursor = it->position() + it->length();
        }
        return result + message.substr(cursor);
    };
    std::ostringstream text, jsonl, csv, summary;
    const auto lost = dropped.load();
    text << "Events dropped due to queue contention: " << lost << "\n";
    csv << "elapsed_ms,session,target_kbps,encoded_kbps,payload_kbps,wire_kbps,pcm_ms,queue_depth,queue_ms,encode_mean_ms,encode_max_ms,discarded,acl_free,acl_waits,acl_retries,hci_completed,send_errors,underruns,overrun_frames,encoder_errors\n";
    std::string last_stage;
    for (const auto &entry : records) {
        if (scope == Scope::Session && (!context.id || entry.context.id != context.id)) continue;
        if (!named && (entry.module == "devices" || entry.message.find("name=") != std::string::npos) &&
            entry.function != "read_settings" && entry.function != "save_settings") continue;
        const auto timestamp = iso_time(entry.unix_ms);
        const auto address = peer_label(entry.context.address);
        const auto message = hide_addresses(entry.message);
        if (entry.module == "audio") {
            csv << entry.elapsed << ',' << entry.context.id << ',' << message << '\n';
            continue;
        }
        if (entry.severity == Severity::Error)
            summary << timestamp << ' ' << message << " | preceding state: " << last_stage << '\n';
        if (entry.function == "notify_state") last_stage = message;
        if (scope == Scope::All && current_level.load() == Level::Info && entry.severity == Severity::Debug &&
            (captured_failure < 0 || entry.elapsed < captured_failure - 30000 || entry.elapsed > captured_failure + 10000)) continue;
        text << timestamp << " +" << entry.elapsed << "ms " << label(entry.severity) << " [" << entry.module << '/'
             << entry.function << "] session=" << entry.context.id << " peer=" << address << " ACL=" << entry.handle
             << " CID=" << entry.cid << ' ' << entry.direction << ' ' << message;
        if (message.empty() || message.back() != '\n') text << '\n';
        Json row{{"utc", timestamp}, {"elapsed_ms", entry.elapsed}, {"severity", label(entry.severity)}, {"module", entry.module}, {"function", entry.function}, {"session", entry.context.id}, {"pairing_address", address}, {"mode", entry.context.origin}, {"acl_handle", entry.handle == 0xffff ? Json(nullptr) : Json(entry.handle)}, {"avdtp_cid", entry.cid}, {"direction", entry.direction}, {"message", message}};
        if (named && !entry.context.name.empty()) row["device_name"] = entry.context.name;
        jsonl << dump(row) << '\n';
    }
    Json devices = Json::array(), codecs = Json::object();
    for (const auto &[address, name] : peers) {
        if (scope == Scope::Session && address != context.address) continue;
        Json entry{{"address", peer_label(address)}, {"selected_session", address == context.address ? context.id : 0}};
        if (named) entry["name"] = name;
        devices.push_back(std::move(entry));
    }
    for (const auto &[address, values] : codec_caps) {
        if (scope == Scope::Session && address != context.address) continue;
        codecs[peer_label(address)] = Json::parse(values);
    }
    if (captured_failure < 0)
        summary << "No failure captured during this process.\n";
    else if (elapsed_ms() < captured_failure + 10000)
        summary << "Recovery capture still in progress at export time.\n";
    return write_zip(path, {{"diagnostics.txt", text.str()}, {"events.jsonl", jsonl.str()}, {"device-state.json", dump(devices, 2)}, {"codec-capabilities.json", dump(codecs, 2)}, {"audio-stats.csv", csv.str()}, {"settings.json", safe_settings}, {"build-info.txt", "SSC On Windows 0.2.0\nCommit: " SSC_SOURCE_REVISION "\nBuilt: " __DATE__ " " __TIME__ "\n"}, {"failure-summary.txt", summary.str()}});
}
} // namespace diagnostic
