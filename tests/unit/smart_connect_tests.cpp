// SPDX-License-Identifier: MIT
#include "doctest/doctest.h"
#include "auto_connect.h"
#include "acl_stall.h"
#include "aptx_encoder.h"
#include "connection_session.h"
#include "session_device_name.h"

TEST_CASE("A reconnect cannot publish the previous LDAC peer's name") {
    const std::string vvt = "02:00:00:00:00:01", qcy = "02:00:00:00:00:02";
    device_identity::SessionName session;
    session.reset(vvt, 1);
    const auto old = session.owner;
    REQUIRE(session.accept(old, vvt, "VVT-1"));
    CHECK(session.read(vvt, 1) == "VVT-1");
    CHECK(session.read(qcy, 1).empty()); // UI selection can differ from the stream.

    session.reset(qcy, 5);
    CHECK(session.read(qcy, 5).empty());
    CHECK_FALSE(session.accept(old, vvt, "VVT-1"));
    CHECK_FALSE(session.accept(session.owner, vvt, "VVT-1"));
    REQUIRE(session.accept(session.owner, qcy, "QCY AilyBuds Pro+"));
    CHECK(session.read(qcy, 5) == "QCY AilyBuds Pro+");

    const auto old_qcy = session.owner;
    session.reset(vvt, 7);
    CHECK_FALSE(session.accept(old_qcy, qcy, "QCY AilyBuds Pro+"));
    CHECK_FALSE(session.accept(old, vvt, "Stale same-peer reply"));
    REQUIRE(session.accept(session.owner, vvt, "VVT-1"));
    CHECK(session.read(vvt, 7) == "VVT-1");
}

TEST_CASE("One local signaling retry keeps the format after a receiver-side interruption") {
    using connection_session::CodecResult;
    using connection_session::retry_outgoing_codec;
    CHECK(retry_outgoing_codec(true, CodecResult::Released));
    CHECK(retry_outgoing_codec(true, CodecResult::TimedOut));
    CHECK(retry_outgoing_codec(true, CodecResult::Busy));
    CHECK_FALSE(retry_outgoing_codec(false, CodecResult::TimedOut));
    CHECK_FALSE(retry_outgoing_codec(true, CodecResult::Rejected));
    CHECK_FALSE(retry_outgoing_codec(true, CodecResult::Unavailable));
}

TEST_CASE("Idle auto-connect waits for incoming and never sweeps the offline list") {
    using namespace auto_connect;
    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds"}, {"AirPods", "AirPods"}, {"VVT", "VVT"}, {"QCY", "QCY"}, {"Tinbuds", "Tinbuds"}};
    policy.reset_attempts(0);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 7999) == nullptr);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 8000) == nullptr);
    policy.observe({}, 20000);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 120000) == nullptr);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 86'400'000) == nullptr);

    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "VVT", 120001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "VVT", 120001)->address == "VVT");
    policy.connected("VVT", 120002);
    policy.reset_attempts(130000);
    REQUIRE(policy.next(devices, Mode::Smart, "VVT", "Buds", 130001));
    CHECK(policy.next(devices, Mode::Smart, "VVT", "Buds", 130001)->address == "Buds");
    CHECK(policy.next(devices, Mode::Last, "VVT", "Buds", 130001) == nullptr);
    CHECK(policy.next(devices, Mode::Off, "VVT", "Buds", 130001) == nullptr);
}

TEST_CASE("A still-visible receiver does not receive repeated pages") {
    using namespace auto_connect;
    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds", 1}, {"AirPods", "AirPods"}, {"VVT", "VVT"}};
    policy.observe({"VVT"}, 9000);
    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "", 9001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 9001)->address == "VVT");
    policy.attempted("VVT", 9001);
    policy.observe({"VVT"}, 40'000);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 40'001) == nullptr);
    policy.observe({}, 60'000);
    policy.observe({"VVT", "AirPods"}, 80'000);
    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "", 80'001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 80'001)->address == "AirPods");
    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "VVT", 80'001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "VVT", 80'001)->address == "VVT");
}

TEST_CASE("Incoming can preempt only an unestablished automatic ACL page") {
    using namespace auto_connect;
    CHECK(accepts_incoming(false, false, false));
    CHECK(accepts_incoming(true, true, true));
    CHECK_FALSE(accepts_incoming(true, false, true));
    CHECK_FALSE(accepts_incoming(true, true, false));
    CHECK_FALSE(accept_command_ready(true, false, false));
    CHECK_FALSE(accept_command_ready(false, true, false));
    CHECK_FALSE(accept_command_ready(false, false, true));
    CHECK(accept_command_ready(false, false, false));

    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds"}, {"AirPods", "AirPods"}};
    policy.manual_disconnect("Buds");
    policy.reset_attempts(100);
    CHECK(policy.next(devices, Mode::Smart, "Buds", "Buds", 101) == nullptr);
    policy.manual_connect("Buds");
    policy.set_allowed("AirPods", false);
    CHECK(policy.next(devices, Mode::Smart, "Buds", "AirPods", 101) == nullptr);
    REQUIRE(policy.next(devices, Mode::Smart, "Buds", "Buds", 101));
    policy.attempted("Buds", 101, true);
    CHECK(policy.next(devices, Mode::Smart, "Buds", "Buds", 102) == nullptr);
    CHECK(policy.next(devices, Mode::Smart, "Buds", "Buds", 5102)->address == "Buds");
}

TEST_CASE("aptX HD reduces packet cadence within the payload MTU") {
    CHECK(aptx::packet_samples(AudioCodec::AptxHd, 48000, 667) == 384);
    CHECK(aptx::packet_samples(AudioCodec::AptxHd, 44100, 667) == 352);
    CHECK(aptx::packet_samples(AudioCodec::AptxHd, 48000, 385) == 256);
    CHECK(aptx::packet_samples(AudioCodec::Aptx, 48000, 667) == 256);
    CHECK(aptx::packet_samples(AudioCodec::AptxLl, 48000, 667) == 360);
}

TEST_CASE("Credit starvation distinguishes periodic HCI completion from a vanished completion stream") {
    using acl_flow::Stall;
    using Change = Stall::Change;
    Stall link;
    CHECK(link.sample(100, 0, true, 2215) == Change::Entered);
    CHECK(link.sample(2599, 0, true, 2215) == Change::None);
    CHECK(link.sample(2600, 0, true, 2215) == Change::Stalled);
    CHECK(link.sample(6100, 0, true, 2215) == Change::None);
    CHECK(link.sample(6200, 3, true, 2217) == Change::Recovered);

    CHECK(link.sample(6250, 0, true, 2218) == Change::Entered);
    for (uint64_t i = 1; i < 8; ++i)
        CHECK(link.sample(6250 + i * 800, 0, true, 2218 + i) == Change::None);
    CHECK(link.sample(13000, 0, false, 2225) == Change::Recovered);
}


TEST_CASE("An unsuccessful incoming connection leaves one page for a freshly observed peer") {
    using namespace auto_connect;
    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds"}, {"AirPods", "AirPods"}};
    policy.attempted("AirPods", 100, true);
    CHECK(policy.next(devices, Mode::Smart, "Buds", "", 40'000) == nullptr);
    policy.observe({"AirPods"}, 40'000);
    const auto *next = policy.next(devices, Mode::Smart, "Buds", "", 40'001);
    REQUIRE(next);
    CHECK(next->address == "AirPods");
    policy.attempted("AirPods", 40'001);
    policy.observe({"AirPods"}, 80'000);
    CHECK(policy.next(devices, Mode::Smart, "Buds", "", 80'001) == nullptr);
}

TEST_CASE("Automatic receiver discovery retries only empty or missing incomplete SSC capabilities") {
    using connection_session::retry_receiver_discovery;
    CHECK(retry_receiver_discovery(true, true, true, false, false));
    CHECK(retry_receiver_discovery(true, true, false, true, true));
    CHECK_FALSE(retry_receiver_discovery(true, true, false, false, true));
    CHECK_FALSE(retry_receiver_discovery(true, true, false, true, false));
    CHECK_FALSE(retry_receiver_discovery(false, true, true, true, true));
    CHECK_FALSE(retry_receiver_discovery(true, false, true, true, true));
}
