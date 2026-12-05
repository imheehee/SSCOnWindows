// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <string>
#include <utility>

namespace device_identity {
struct NameRequest {
    std::string address;
    uint16_t cid = 0;
};

struct SessionName {
    void reset(std::string peer = {}, uint16_t connection = 0) {
        owner = {std::move(peer), connection};
        name.clear();
    }

    bool accept(const NameRequest &request, const std::string &address, std::string value) {
        if (!owner.cid || owner.cid != request.cid || owner.address != address || request.address != address || value.empty() || value.find_first_of("\r\n") != std::string::npos)
            return false;
        name = std::move(value);
        return true;
    }

    std::string read(const std::string &address, uint16_t cid) const {
        return cid && owner.cid == cid && owner.address == address ? name : std::string{};
    }

    NameRequest owner;
    std::string name;
};
} // namespace device_identity
