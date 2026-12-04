// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace auto_connect {
enum class Mode { Smart,
                  Last,
                  Off };

struct Device {
    std::string address;
    std::string name;
    int priority = 0;
};

struct IncomingPeer {
    std::string address;
    bool security_first;
};

class Policy {
public:
    bool allowed(Mode mode, const std::string &address, const std::string &last) const {
        return mode != Mode::Off && (mode == Mode::Smart || address == last) &&
               disabled_.count(address) == 0 && disconnected_.count(address) == 0;
    }

    void set_allowed(const std::string &address, bool allow) {
        if (allow)
            disabled_.erase(address);
        else
            disabled_.insert(address);
        attempts_.erase(address);
    }

    void manual_disconnect(const std::string &address) {
        disconnected_.insert(address);
    }

    void manual_connect(const std::string &address) {
        disconnected_.erase(address);
        attempts_.erase(address);
    }

    void reset_attempts() {
        attempts_.clear();
    }

    const Device *next(const std::vector<Device> &devices, Mode mode,
                       const std::string &last, const std::string &incoming, uint64_t now) const {
        const Device *best = nullptr;
        for (const auto &candidate : devices) {
            if (!allowed(mode, candidate.address, last)) continue;
            const auto state = attempts_.find(candidate.address);
            if (candidate.address == incoming) {
                if (state == attempts_.end() || state->second.incoming_after <= now) return &candidate;
                return nullptr;
            }
            if (state != attempts_.end() && (state->second.count >= 2 || state->second.after > now)) continue;
            // An explicit priority wins. Otherwise keep the last successful peer first.
            if (!best || candidate.priority > best->priority ||
                (candidate.priority == best->priority && candidate.address == last))
                best = &candidate;
        }
        return best;
    }

    void attempted(const std::string &address, uint64_t now, bool incoming = false) {
        auto &attempt = attempts_[address];
        ++attempt.count;
        attempt.after = now + 30000;
        if (incoming) attempt.incoming_after = now + 5000;
    }

private:
    struct Attempt {
        unsigned count = 0;
        uint64_t after = 0;
        uint64_t incoming_after = 0;
    };
    std::map<std::string, Attempt> attempts_;
    std::set<std::string> disabled_, disconnected_;
};
} // namespace auto_connect
