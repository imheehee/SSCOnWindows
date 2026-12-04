// SPDX-License-Identifier: MIT
#include "doctest/doctest.h"
#include "auto_connect.h"
#include "aptx_encoder.h"

TEST_CASE("Idle auto-connect waits for incoming and never sweeps the offline list") {
    using namespace auto_connect;
    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds"}, {"AirPods", "AirPods"}, {"VVT", "VVT"}, {"QCY", "QCY"}, {"Tinbuds", "Tinbuds"}};
    policy.reset_attempts(0);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 7999) == nullptr);
    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "", 8000));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 8000)->address == "AirPods");
    policy.attempted("AirPods", 8000);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 120000) == nullptr);

    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "VVT", 120001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "VVT", 120001)->address == "VVT");
    policy.connected("VVT", 120002);
    policy.reset_attempts(130000);
    REQUIRE(policy.next(devices, Mode::Smart, "VVT", "Buds", 130001));
    CHECK(policy.next(devices, Mode::Smart, "VVT", "Buds", 130001)->address == "Buds");
    CHECK(policy.next(devices, Mode::Last, "VVT", "Buds", 130001) == nullptr);
    CHECK(policy.next(devices, Mode::Off, "VVT", "Buds", 130001) == nullptr);
}

TEST_CASE("Inquiry evidence outranks a blind page and failures cool down independently") {
    using namespace auto_connect;
    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds", 1}, {"AirPods", "AirPods"}, {"VVT", "VVT"}};
    policy.reset_attempts(100);
    policy.seen("VVT", 9000);
    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "", 9001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 9001)->address == "VVT");
    policy.attempted("VVT", 9001);
    policy.seen("VVT", 11000);
    policy.seen("AirPods", 11000);
    REQUIRE(policy.next(devices, Mode::Smart, "AirPods", "", 11001));
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 11001)->address == "AirPods");
    policy.attempted("AirPods", 11001);
    policy.attempted("Buds", 11500);
    policy.seen("VVT", 19200);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 19201)->address == "VVT");
    policy.attempted("VVT", 19201);
    policy.seen("VVT", 30000);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 30000) == nullptr);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "VVT", 30000)->address == "VVT");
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
