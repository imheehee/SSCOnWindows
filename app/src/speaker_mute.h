// SPDX-License-Identifier: MIT
#pragma once

#include <map>
#include <mutex>
#include <optional>
#include <string>

class SpeakerMute {
public:
    using Read = std::optional<bool> (*)(const std::wstring &);
    using Write = bool (*)(const std::wstring &, bool);

    SpeakerMute();
    SpeakerMute(Read read, Write write)
        : read_(read), write_(write) {}
    ~SpeakerMute() {
        std::lock_guard<std::mutex> lock(mutex_);
        restore();
    }

    bool start_loopback(const std::wstring &endpoint) {
        std::lock_guard<std::mutex> lock(mutex_);
        worker_active_ = true;
        endpoint_ = endpoint;
        return !enabled_ || acquire();
    }

    void begin_reconfiguration() {
        std::lock_guard<std::mutex> lock(mutex_);
        reconfiguring_ = true;
    }

    void end_reconfiguration() {
        std::lock_guard<std::mutex> lock(mutex_);
        reconfiguring_ = false;
        if (!worker_active_) {
            endpoint_.clear();
            restore();
        }
    }

    void worker_finished() {
        std::lock_guard<std::mutex> lock(mutex_);
        worker_active_ = false;
        if (!reconfiguring_) {
            endpoint_.clear();
            restore();
        }
    }

    bool set_enabled(bool enabled) {
        std::lock_guard<std::mutex> lock(mutex_);
        enabled_ = enabled;
        if (!enabled_) return restore();
        return endpoint_.empty() || acquire();
    }

private:
    bool acquire() {
        if (endpoint_.empty()) return false;
        if (original_.count(endpoint_)) return true;
        const auto mute = read_(endpoint_);
        if (!mute) return false;
        auto entry = original_.emplace(endpoint_, *mute).first;
        if (!*mute && !write_(endpoint_, true)) {
            original_.erase(entry);
            return false;
        }
        return true;
    }

    bool restore() {
        for (auto it = original_.begin(); it != original_.end();) {
            if (write_(it->first, it->second))
                it = original_.erase(it);
            else
                ++it;
        }
        return original_.empty();
    }

    std::mutex mutex_;
    Read read_;
    Write write_;
    std::wstring endpoint_;
    std::map<std::wstring, bool> original_;
    bool worker_active_ = false;
    bool enabled_ = true;
    bool reconfiguring_ = false;
};
