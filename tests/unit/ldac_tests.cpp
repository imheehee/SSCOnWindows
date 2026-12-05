// SPDX-License-Identifier: MIT
#include "doctest/doctest.h"
#include "ldac_encoder.h"
#include "audio_timing.h"

TEST_CASE("Sony libldac encodes each supported PCM format and transport rate") {
    for (auto rate : {44100u, 48000u, 88200u, 96000u}) {
        CHECK(ldac::rate_for(ldac::rate_bit(rate)) == rate);
        for (bool pcm24 : {false, true}) {
            for (auto quality : {EncoderQuality::High, EncoderQuality::Standard, EncoderQuality::Mobile}) {
                const auto kbps = (rate == 44100 || rate == 88200 ? 303u : 330u) *
                                  (3u - static_cast<unsigned>(quality));
                CHECK(ldac::bitrate_base(rate) * (3u - static_cast<unsigned>(quality)) == kbps);
                LdacEncoder encoder(pcm24);
                CHECK_FALSE(encoder.init(666, quality, rate, 2));
                CHECK_FALSE(encoder.init(667, quality, rate, 1));
                REQUIRE(encoder.init(667, quality, rate, 2));
                std::array<uint8_t, 1024> pcm{};
                std::array<uint8_t, 1024> out{};
                uint32_t bytes_total = 0, frames_total = 0;
                for (unsigned i = 0; i < 96; ++i) {
                    uint32_t size = out.size(), count = 0;
                    REQUIRE(encoder.encode(pcm.data(), pcm24 ? 1024 : 512, out.data(), &size, &count));
                    if (count) CHECK(out[0] == 0xaa);
                    CHECK(size + 1 <= 667);
                    CHECK(count <= 15);
                    bytes_total += size;
                    frames_total += count;
                }
                REQUIRE(frames_total > 0);
                CHECK(encoder.get_bitrate_kbps() == kbps);
                const auto represented = frames_total * ldac::frame_samples(rate);
                CHECK(represented <= 96 * encoder.get_pcm_frames_per_encode());
                CHECK(represented >= 90 * encoder.get_pcm_frames_per_encode());
                CHECK(static_cast<double>(bytes_total) * 8 * rate / represented / 1000 ==
                      doctest::Approx(kbps).epsilon(0.002));
            }
        }
    }
}

TEST_CASE("LDAC quality changes on the same encoder handle") {
    LdacEncoder encoder(false);
    REQUIRE(encoder.init(667, EncoderQuality::High, 48000, 2));
    std::array<uint8_t, 512> pcm{};
    std::array<uint8_t, 1024> out{};
    for (auto mode : {EncoderQuality::High, EncoderQuality::Mobile, EncoderQuality::Standard, EncoderQuality::High}) {
        REQUIRE(encoder.set_quality(mode));
        for (unsigned i = 0; i < 32; ++i) {
            uint32_t size = out.size(), count = 0;
            REQUIRE(encoder.encode(pcm.data(), pcm.size(), out.data(), &size, &count));
            CHECK(size + 1 <= 667);
        }
        CHECK(encoder.get_bitrate_kbps() == 330u * (3u - static_cast<unsigned>(mode)));
    }
}

TEST_CASE("LDAC rejects ambiguous vendor rates") {
    CHECK(ldac::rate_for(0) == 0);
    CHECK(ldac::rate_for(ldac::rates) == 0);
    CHECK(ldac::rate_bit(192000) == 0);
}

TEST_CASE("LDAC S24 preserves low significant sample bits and uses an explicit RTP timeline") {
    const uint8_t pcm32[]{0, 0xab, 0x12, 0, 0xff, 0x11, 0x22, 0x80};
    uint8_t packed[6]{};
    ldac::pack_pcm24(pcm32, packed, 2);
    CHECK(packed[0] == 0xab);
    CHECK(packed[1] == 0x12);
    CHECK(packed[3] == 0x11);
    CHECK(packed[5] == 0x80);

    uint8_t rtp[ldac::rtp_bytes]{};
    audio_timing::media_rtp_header(rtp, 0x1234, 0x89abcdef, false, 0x11223344);
    const uint8_t expected[]{0x80, 0x60, 0x12, 0x34, 0x89, 0xab, 0xcd, 0xef, 0x11, 0x22, 0x33, 0x44};
    for (std::size_t i = 0; i < sizeof(expected); ++i) CHECK(rtp[i] == expected[i]);
}
