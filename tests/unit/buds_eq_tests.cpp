#include "buds_protocol.h"
#include "pcm_equalizer.h"
#include "eq_presets.h"
#include "doctest/doctest.h"

TEST_CASE("Buds framing accepts split messages and rejects an invalid checksum") {
    buds::Decoder decoder;
    auto packet = buds::command(buds::equalizer, 5);
    int accepted = 0;
    const auto receive = [&](uint8_t id, const uint8_t *data, size_t length) {
        CHECK(id == buds::equalizer);
        REQUIRE(length == 1);
        CHECK(data[0] == 5);
        ++accepted;
    };
    decoder.append(packet.data(), 3, receive);
    CHECK(accepted == 0);
    decoder.append(packet.data() + 3, packet.size() - 3, receive);
    CHECK(accepted == 1);
    packet[5] ^= 1;
    decoder.append(packet.data(), packet.size(), receive);
    CHECK(accepted == 1);
}

TEST_CASE("Buds status checks lengths and maps unknown battery correctly") {
    std::array<uint8_t, 27> data{};
    data[2] = 90;
    data[3] = 89;
    data[7] = 255;
    data[9] = 5;
    data[12] = 2;
    data[26] = 1;
    buds::Status status;
    CHECK_FALSE(buds::parse_status(data.data(), 12, status));
    REQUIRE(buds::parse_status(data.data(), data.size(), status));
    CHECK(status.left == 90);
    CHECK(status.right == 89);
    CHECK(status.battery_case == -1);
    CHECK(status.eq == 5);
    CHECK(status.noise_mode == 2);
    CHECK(status.detect == 1);
}

TEST_CASE("PCM EQ bypass is exact, preamp reserves headroom and channels stay separate") {
    pcm_eq::Processor processor;
    pcm_eq::Settings settings;
    settings.bands[5] = 12;
    std::array<int16_t, 4800> pcm{};
    for (size_t i = 0; i < pcm.size(); i += 2) pcm[i] = 12000;
    const auto original = pcm;
    processor.configure(settings, 48000);
    processor.process(pcm.data(), pcm.size() / 2, 2, 32767.);
    CHECK(pcm == original);

    settings.enabled = true;
    CHECK(pcm_eq::headroom(settings, 48000) == -12);
    CHECK(pcm_eq::response(settings, 48000, 1000) == doctest::Approx(0).epsilon(.000001));
    processor.configure(settings, 48000);
    processor.process(pcm.data(), pcm.size() / 2, 2, 32767.);
    CHECK(pcm[pcm.size() - 2] == doctest::Approx(3014).epsilon(.01));
    for (size_t i = 1; i < pcm.size(); i += 2) CHECK(pcm[i] == 0);
    settings.enabled = false;
    processor.configure(settings, 48000);
    processor.process(pcm.data(), pcm.size() / 2, 2, 32767.);
    pcm = original;
    processor.process(pcm.data(), pcm.size() / 2, 2, 32767.);
    CHECK(pcm == original);
}

TEST_CASE("Built-in presets use the PCM path with bounded gain and consistent graph headroom") {
    for (const auto &preset : pcm_eq::presets) {
        pcm_eq::Settings settings;
        settings.enabled = preset.values[0] != 0;
        settings.preamp = preset.values[1];
        std::copy_n(preset.values.begin() + 2, settings.bands.size(), settings.bands.begin());
        for (const auto gain : settings.bands) CHECK(std::abs(gain) <= 12);
        for (unsigned rate : {44100u, 48000u, 96000u}) {
            const auto raw = pcm_eq::response(settings, rate, 1000, false);
            const auto wet = pcm_eq::response(settings, rate, 1000);
            CHECK(wet == doctest::Approx(raw + pcm_eq::headroom(settings, rate)));
            pcm_eq::Processor processor;
            processor.configure(settings, rate);
            std::array<int32_t, 4096> samples{};
            for (size_t i = 0; i < samples.size(); ++i)
                samples[i] = static_cast<int32_t>(0.35 * 536870912 * std::sin(i * .143));
            processor.process(samples.data(), samples.size() / 2, 2, 536870912.);
            CHECK(processor.clipped_samples() == 0);
        }
    }
}
