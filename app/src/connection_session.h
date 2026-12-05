// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace connection_session {
// The VVT-1 was reported failing before SEP discovery. Use a separate
// security phase for it so link failure can be distinguished from profile rejection.
constexpr bool authenticate_before_profile(std::string_view name) {
    return name == "VVT-1" || name == "CVJ VVT-1";
}

enum class SecurityStage { Idle,
                           OpenAcl,
                           WaitAcl,
                           WaitSecurity,
                           StartProfile,
                           WaitPeerProfile,
                           Profile };

inline constexpr uint64_t vvt_peer_profile_wait_ms = 500;

constexpr bool peer_profile_wait_elapsed(uint64_t elapsed_ms) {
    return elapsed_ms >= vvt_peer_profile_wait_ms;
}

constexpr bool authenticated_acl(uint16_t expected, uint16_t actual, uint8_t level,
                                 uint8_t required, uint8_t status) {
    return expected != 0xffff && expected == actual && status == 0 && level >= required;
}

// Read only BR/EDR connection signaling. Never inspect HCI key or payload data.
struct L2capConnectionSignal {
    uint16_t handle = 0, psm = 0, source_cid = 0, destination_cid = 0, result = 0, status = 0;
    uint8_t code = 0, id = 0;
};

constexpr L2capConnectionSignal l2cap_connection_signal(const uint8_t *packet, size_t size) {
    if (size < 12) return {};
    const auto le16 = [packet](size_t offset) {
        return static_cast<uint16_t>(packet[offset] | (static_cast<uint16_t>(packet[offset + 1]) << 8));
    };
    const auto handle = le16(0);
    const auto payload_length = le16(4);
    const auto command_length = le16(10);
    if ((handle & 0x3000) == 0x1000 || le16(6) != 1 || le16(2) != size - 4 ||
        payload_length > size - 8 || payload_length < 4 || command_length > payload_length - 4) return {};
    if (packet[8] == 2 && command_length == 4)
        return {static_cast<uint16_t>(handle & 0x0fff), le16(12), le16(14), 0, 0, 0, 2, packet[9]};
    if (packet[8] == 3 && command_length == 8)
        return {static_cast<uint16_t>(handle & 0x0fff), 0, le16(14), le16(12), le16(16), le16(18), 3, packet[9]};
    return {};
}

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

constexpr bool retry_receiver_discovery(bool automatic, bool receiver_initiated, bool empty,
                                        bool incomplete, bool missing_requested_ssc) {
    return automatic && receiver_initiated && (empty || (incomplete && missing_requested_ssc));
}

enum class CodecResult { Unavailable,
                         Pending,
                         Ready,
                         DispatchFailed,
                         Busy,
                         Rejected,
                         Released,
                         TimedOut,
                         Invalid };

constexpr bool retry_outgoing_codec(bool incoming, CodecResult result) {
    return incoming && (result == CodecResult::Released || result == CodecResult::TimedOut || result == CodecResult::Busy);
}
} // namespace connection_session
