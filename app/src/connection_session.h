// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>

namespace connection_session {
enum class SignalingEvent { Current,
                            Outgoing,
                            Incoming,
                            Reject,
                            Ignore };

constexpr SignalingEvent classify_signaling(uint16_t active_cid, uint16_t event_cid, bool success, bool outgoing,
                                            bool current_peer, bool standby_peer) {
    if (active_cid && event_cid == active_cid && current_peer) return SignalingEvent::Current;
    if (!active_cid && outgoing && current_peer) return SignalingEvent::Outgoing;
    if (!active_cid && !outgoing && success && standby_peer) return SignalingEvent::Incoming;
    return success && event_cid != active_cid ? SignalingEvent::Reject : SignalingEvent::Ignore;
}

constexpr bool accepts_media_event(uint16_t active_cid, uint8_t active_seid, uint16_t cid, uint8_t seid) {
    return active_cid && active_seid && active_cid == cid && active_seid == seid;
}

// AVDTP release has no power state; only the active ACL's HCI reason
// can justify skipping immediate retries.
constexpr bool wait_after_disconnect(uint8_t reason) {
    return reason == 0x13 || reason == 0x15 || reason == 0x16;
}

constexpr bool current_generation(uint64_t active, uint64_t posted) {
    return active == posted;
}
} // namespace connection_session
