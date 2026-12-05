// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

namespace acl_flow {
// Runs on the BTstack loop. USB write completion is not an HCI credit return.
struct Stall {
    enum class Change { None,
                        Entered,
                        Recovered,
                        Stalled };
    Change sample(uint64_t now_ms, int credits, bool queued, uint64_t completed) {
        if (!queued || credits != 0) {
            const bool recovered = waiting;
            *this = {};
            return recovered ? Change::Recovered : Change::None;
        }
        if (!waiting || completed != previous_completed) {
            const bool entered = !waiting;
            waiting = true;
            since_ms = now_ms;
            previous_completed = completed;
            fired = false;
            return entered ? Change::Entered : Change::None;
        }
        if (!fired && now_ms - since_ms >= 2500) {
            fired = true;
            return Change::Stalled;
        }
        return Change::None;
    }
    uint64_t since_ms = 0, previous_completed = 0;
    bool waiting = false, fired = false;
};
} // namespace acl_flow
