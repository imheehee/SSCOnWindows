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

constexpr bool accepts_incoming(bool outgoing, bool automatic, bool paging) {
    return !outgoing || (automatic && paging);
}

constexpr bool accept_command_ready(bool page, bool inquiry, bool name_request) {
    return !page && !inquiry && !name_request;
}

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
        observed_.erase(address);
    }

    void manual_disconnect(const std::string &address) {
        disconnected_.insert(address);
    }

    void manual_connect(const std::string &address) {
        disconnected_.erase(address);
        attempts_.erase(address);
        observed_.erase(address);
    }

    void reset_attempts(uint64_t now) {
        idle_since_ = now;
        blind_used_ = false;
        observed_.clear();
    }

    void seen(const std::string &address, uint64_t now) {
        observed_[address] = now;
    }

    const Device *next(const std::vector<Device> &devices, Mode mode,
                       const std::string &last, const std::string &incoming, uint64_t now) const {
        if (!incoming.empty()) {
            for (const auto &candidate : devices) {
                if (candidate.address != incoming || !allowed(mode, incoming, last)) continue;
                const auto state = attempts_.find(incoming);
                if (state == attempts_.end() || state->second.incoming_after <= now) return &candidate;
                return nullptr;
            }
        }
        const Device *best = nullptr;
        bool best_seen = false;
        for (const auto &candidate : devices) {
            if (!allowed(mode, candidate.address, last)) continue;
            const auto state = attempts_.find(candidate.address);
            if (state != attempts_.end() && state->second.after > now) continue;
            const bool recent = recently_seen(candidate.address, now);
            // Allow one blind page after an incoming-only observation window.
            if (!recent && (blind_used_ || now - idle_since_ < 8000)) continue;
            if (!best || (recent && !best_seen) ||
                (recent == best_seen && (candidate.priority > best->priority ||
                                         (candidate.priority == best->priority && candidate.address == last)))) {
                best = &candidate;
                best_seen = recent;
            }
        }
        return best;
    }

    void attempted(const std::string &address, uint64_t now, bool incoming = false) {
        if (!incoming && !recently_seen(address, now)) blind_used_ = true;
        observed_.erase(address);
        auto &attempt = attempts_[address];
        attempt.after = now + (10000ULL << std::min(attempt.failures, 3u));
        ++attempt.failures;
        if (incoming) attempt.incoming_after = now + 5000;
    }

    void connected(const std::string &address, uint64_t now) {
        attempts_.erase(address);
        reset_attempts(now);
    }

    bool recently_seen(const std::string &address, uint64_t now) const {
        const auto it = observed_.find(address);
        return it != observed_.end() && now - it->second < 8000;
    }

private:
    struct Attempt {
        unsigned failures = 0;
        uint64_t after = 0;
        uint64_t incoming_after = 0;
    };
    uint64_t idle_since_ = 0;
    bool blind_used_ = false;
    std::map<std::string, uint64_t> observed_;
    std::map<std::string, Attempt> attempts_;
    std::set<std::string> disabled_, disconnected_;
};
} // namespace auto_connect
