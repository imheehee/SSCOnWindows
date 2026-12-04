// SPDX-License-Identifier: MIT
#include "doctest/doctest.h"
#include "auto_connect.h"
#include "aptx_encoder.h"

TEST_CASE("Automatic connection orders registered peers and rotates after failure") {
    using namespace auto_connect;
    Policy policy;
    const std::vector<Device> devices{{"Buds", "Buds"}, {"AirPods", "AirPods"}, {"VVT", "VVT"}};
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 0)->address == "AirPods");
    policy.attempted("AirPods", 0);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 4000)->address == "Buds");
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "VVT", 4000)->address == "VVT");
    CHECK(policy.next(devices, Mode::Last, "AirPods", "VVT", 4000) == nullptr);
    CHECK(policy.next(devices, Mode::Off, "AirPods", "VVT", 4000) == nullptr);
}

TEST_CASE("Manual disconnect and a device opt-out stay scoped to that device") {
    using namespace auto_connect;
    Policy policy;
    std::vector<Device> devices{{"Buds", "Buds", 1}, {"AirPods", "AirPods"}};
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 0)->address == "Buds");
    policy.manual_disconnect("Buds");
    policy.reset_attempts();
    CHECK(policy.next(devices, Mode::Smart, "Buds", "Buds", 0)->address == "AirPods");
    policy.manual_connect("Buds");
    policy.set_allowed("AirPods", false);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "AirPods", 0)->address == "Buds");
    policy.attempted("Buds", 0);
    policy.attempted("Buds", 30000);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "", 120000) == nullptr);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "Buds", 120000)->address == "Buds");
    policy.attempted("Buds", 120000, true);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "Buds", 120100) == nullptr);
    CHECK(policy.next(devices, Mode::Smart, "AirPods", "Buds", 125001)->address == "Buds");
}

TEST_CASE("aptX HD reduces packet cadence within the payload MTU") {
    CHECK(aptx::packet_samples(AudioCodec::AptxHd, 48000, 667) == 384);
    CHECK(aptx::packet_samples(AudioCodec::AptxHd, 44100, 667) == 352);
    CHECK(aptx::packet_samples(AudioCodec::AptxHd, 48000, 385) == 256);
    CHECK(aptx::packet_samples(AudioCodec::Aptx, 48000, 667) == 256);
    CHECK(aptx::packet_samples(AudioCodec::AptxLl, 48000, 667) == 360);
}
