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

    void reset_attempts(uint64_t) {
        observed_.clear();
    }

    void observe(const std::vector<std::string> &addresses, uint64_t now) {
        for (auto it = paged_.begin(); it != paged_.end();) {
            if (std::find(addresses.begin(), addresses.end(), *it) == addresses.end())
                it = paged_.erase(it);
            else
                ++it;
        }
        observed_.clear();
        for (const auto &address : addresses) observed_.emplace(address, now);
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
        for (const auto &candidate : devices) {
            if (!allowed(mode, candidate.address, last)) continue;
            const auto state = attempts_.find(candidate.address);
            if (state != attempts_.end() && state->second.after > now) continue;
            if (!recently_seen(candidate.address, now) || paged_.count(candidate.address)) continue;
            if (!best || candidate.priority > best->priority ||
                (candidate.priority == best->priority && candidate.address == last))
                best = &candidate;
        }
        return best;
    }

    void attempted(const std::string &address, uint64_t now, bool incoming = false) {
        // Receiving a connection does not consume the one outbound page
        // permitted for a device that later answers standby inquiry.
        if (!incoming) paged_.insert(address);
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
    std::set<std::string> paged_;
    std::map<std::string, uint64_t> observed_;
    std::map<std::string, Attempt> attempts_;
    std::set<std::string> disabled_, disconnected_;
};
} // namespace auto_connect
