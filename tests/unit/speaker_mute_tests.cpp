// SPDX-License-Identifier: MIT
#include "doctest/doctest.h"
#include "speaker_mute.h"
#include <vector>

namespace {
struct TestEndpoints {
    static inline std::map<std::wstring, bool> states;
    static inline std::vector<std::pair<std::wstring, bool>> writes;
    static inline bool reject_writes = false;

    static std::optional<bool> read(const std::wstring &id) {
        const auto entry = states.find(id);
        if (entry == states.end()) return std::nullopt;
        return entry->second;
    }

    static bool write(const std::wstring &id, bool value) {
        if (reject_writes) return false;
        writes.emplace_back(id, value);
        states.at(id) = value;
        return true;
    }

    TestEndpoints() {
        states = {{L"speakers", false}, {L"other", true}};
        writes.clear();
        reject_writes = false;
    }

    SpeakerMute mute{read, write};
};
}

TEST_CASE("Speaker mute spans setting retries, stream restarts and endpoint changes") {
    TestEndpoints endpoints;
    auto &mute = endpoints.mute;
    REQUIRE(mute.start_loopback(L"speakers"));
    REQUIRE(TestEndpoints::writes.size() == 1);

    for (unsigned i = 0; i < 25; ++i) {
        mute.begin_reconfiguration();
        mute.worker_finished();
        mute.worker_finished(); // Replacement worker failed before WASAPI init.
        REQUIRE(mute.start_loopback(L"speakers")); // Rollback or new session.
        mute.end_reconfiguration();
        CHECK(TestEndpoints::writes.size() == 1);
    }

    mute.begin_reconfiguration();
    mute.worker_finished();
    REQUIRE(mute.start_loopback(L"other"));
    mute.end_reconfiguration();
    CHECK(TestEndpoints::states.at(L"speakers"));
    CHECK(TestEndpoints::states.at(L"other"));
    CHECK(TestEndpoints::writes.size() == 1);
    mute.worker_finished();
    CHECK_FALSE(TestEndpoints::states.at(L"speakers"));
    CHECK(TestEndpoints::states.at(L"other"));
}

TEST_CASE("Only an explicit disable or a terminal failed reconfiguration restores speakers") {
    TestEndpoints endpoints;
    auto &mute = endpoints.mute;
    REQUIRE(mute.start_loopback(L"speakers"));
    mute.begin_reconfiguration();
    mute.worker_finished();
    REQUIRE(mute.set_enabled(false));
    CHECK_FALSE(TestEndpoints::states.at(L"speakers"));
    REQUIRE(mute.set_enabled(true));
    CHECK(TestEndpoints::states.at(L"speakers"));
    mute.end_reconfiguration();
    CHECK_FALSE(TestEndpoints::states.at(L"speakers"));
    const auto count = TestEndpoints::writes.size();
    mute.worker_finished();
    mute.end_reconfiguration();
    CHECK(TestEndpoints::writes.size() == count);
}

TEST_CASE("Speaker protection rejects an unavailable endpoint and restores after shutdown") {
    {
        TestEndpoints endpoints;
        CHECK_FALSE(endpoints.mute.start_loopback(L"missing"));
        TestEndpoints::reject_writes = true;
        CHECK_FALSE(endpoints.mute.start_loopback(L"speakers"));
        TestEndpoints::reject_writes = false;
        REQUIRE(endpoints.mute.start_loopback(L"speakers"));
        endpoints.mute.begin_reconfiguration();
        endpoints.mute.worker_finished();
        CHECK(TestEndpoints::states.at(L"speakers"));
    }
    CHECK_FALSE(TestEndpoints::states.at(L"speakers"));
}
