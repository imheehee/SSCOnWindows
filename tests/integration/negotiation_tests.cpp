/*
 * negotiation_tests.cpp - A2DP/AVDTP negotiation with a mock transport.
 *
 * The real BtStackTransport parses AVDTP capability events inside btstack's
 * run loop and is not mockable without the full btstack stack + hardware, so
 * the negotiation *decision* (which codec + encode sample rate a stream uses)
 * is exercised here against a MockTransport that only supplies remote caps —
 * exactly the seam the CLI (main.cpp) and the service (a2dp_service.cpp) share
 * through codec_policy.h.
 *
 * SPDX-License-Identifier: MIT
 */

#include "codec_policy.h"
#include "audio_encoder.h"

#include "doctest/doctest.h"
#include <initializer_list>

namespace {

/* Minimal stand-in for BtStackTransport::RemoteCodecCaps plus the two policy
 * calls the negotiation path uses. */
class MockTransport {
public:
    codec_policy::Caps caps_;

    codec_policy::Caps get_remote_caps() const { return caps_; }

    /* What the CLI/service do after seeing the caps: negotiate codec + rate. */
    bool negotiate(AudioCodec requested, uint32_t capture_sr,
                   uint32_t requested_sr, AudioCodec *codec, uint32_t *sr,
                   bool *codec_fb, bool *uhq_fb) const {
        return codec_policy::resolve_stream(
            requested, capture_sr, requested_sr, get_remote_caps(),
            codec, sr, codec_fb, uhq_fb);
    }
};

}  // namespace

TEST_CASE("mock transport: SSC device negotiates SSC + UHQ when advertised") {
    MockTransport t;
    t.caps_.ssc = true;
    t.caps_.ssc_cap = 0x3E;
    t.caps_.ssc_uhq = true;

    AudioCodec codec;
    uint32_t sr;
    bool cf = true, uf = true;
    REQUIRE(t.negotiate(AudioCodec::SSC, 48000, 96000, &codec, &sr, &cf, &uf));
    CHECK(codec == AudioCodec::SSC);
    CHECK(sr == 96000);
    CHECK_FALSE(cf);
    CHECK_FALSE(uf);
}

TEST_CASE("mock transport: UHQ request on a basic-cap device falls back") {
    MockTransport t;
    t.caps_.ssc = true;
    t.caps_.ssc_cap = 0x3C;   /* Buds3 FE: no 0x02 UHQ bit */
    t.caps_.ssc_uhq = false;

    AudioCodec codec;
    uint32_t sr;
    bool cf = true, uf = false;
    REQUIRE(t.negotiate(AudioCodec::SSC, 48000, 96000, &codec, &sr, &cf, &uf));
    CHECK(codec == AudioCodec::SSC);
    CHECK(sr == 48000);
    CHECK_FALSE(cf);
    CHECK(uf);
}

TEST_CASE("mock transport: requested AAC absent -> falls back to SSC") {
    MockTransport t;
    t.caps_.ssc = true;
    t.caps_.sbc = true;
    /* no AAC */

    AudioCodec codec;
    uint32_t sr;
    bool cf = false, uf = true;
    REQUIRE(t.negotiate(AudioCodec::AAC, 48000, 48000, &codec, &sr, &cf, &uf));
    CHECK(codec == AudioCodec::SSC);
    CHECK(sr == 48000);
    CHECK(cf);
    CHECK_FALSE(uf);
}

TEST_CASE("mock transport: no compatible codec -> negotiation fails") {
    MockTransport t;   /* advertises nothing */
    AudioCodec codec;
    uint32_t sr;
    CHECK_FALSE(t.negotiate(AudioCodec::SSC, 48000, 48000, &codec, &sr, nullptr, nullptr));
}
TEST_CASE("SSC selects an advertised legacy sample rate and one wire rate bit") {
    CHECK(codec_policy::ssc_capture_rate(0x38, 44100) == 44100);
    CHECK(codec_policy::ssc_capture_rate(0x38, 0) == 48000);
    CHECK(codec_policy::ssc_capture_rate(0x28, 48000) == 0);
    CHECK(codec_policy::ssc_capture_rate(0x18, 44100) == 0);
    CHECK(codec_policy::ssc_configuration(0x38, 44100) == 0x28);
    CHECK(codec_policy::ssc_configuration(0x20, 44100) == 0x20);
    CHECK(codec_policy::ssc_wire_rate(0x20) == 44100);
    CHECK(codec_policy::ssc_configuration(0x38, 48000) == 0x18);
    CHECK(codec_policy::ssc_configuration(0x18, 44100) == 0);
    CHECK(codec_policy::ssc_configuration(0x28, 48000) == 0);
    CHECK(codec_policy::ssc_configuration(0x3c, 48000) == 0x0c);
    CHECK(codec_policy::ssc_configuration(0x3c, 48000, Ssc48Mode::Standard) == 0x18);
    CHECK(codec_policy::ssc_configuration(0x3c, 48000, Ssc48Mode::HiFi) == 0x0c);
    CHECK(codec_policy::ssc_configuration(0x28, 48000, Ssc48Mode::Standard) == 0);
    CHECK(codec_policy::ssc_configuration(0x18, 48000, Ssc48Mode::HiFi) == 0);
    CHECK(codec_policy::ssc_configuration(0x10, 48000, Ssc48Mode::Standard) == 0x10);
    CHECK(codec_policy::ssc_configuration(0x04, 48000, Ssc48Mode::HiFi) == 0x04);
    CHECK(codec_policy::ssc_configuration(0x0c, 48000) == 0x0c);
    CHECK(codec_policy::ssc_wire_rate(0x18) == 48000);
    CHECK(codec_policy::ssc_wire_rate(0x28) == 44100);
    CHECK(codec_policy::ssc_wire_rate(0x0c) == 48000);
    CHECK(codec_policy::ssc_wire_rate(0x38) == 0);
    CHECK(codec_policy::ssc_configuration(0x3e, 96000) == 0x0e);
    CHECK(codec_policy::ssc_configuration(0x38, 96000) == 0);
    CHECK(codec_policy::ssc_legacy_mode(0x28));
    CHECK_FALSE(codec_policy::ssc_legacy_mode(0x0c));
}

TEST_CASE("44.1 and 48 SSC share the F3 header and frame size") {
    const uint8_t standard_frame[]{0xff, 0xee, 0x1d, 0xf3};  // 192k.golden
    for (uint32_t rate : {44100u, 48000u}) {
        const auto header = codec_policy::ssc_frame_header(standard_frame, sizeof(standard_frame), rate);
        CHECK(header.bitrate_kbps == 192);
        CHECK(header.expected_bytes == 484);
        CHECK(header.sequence == 1);
    }
    const uint8_t uhq_frame[]{0xff, 0xe0, 0x11, 0xe3};  // 584k.golden
    CHECK(codec_policy::ssc_frame_header(uhq_frame, sizeof(uhq_frame), 96000).expected_bytes == 660);
    CHECK(codec_policy::ssc_frame_header(standard_frame, 3, 48000).expected_bytes == 0);
    CHECK(codec_policy::ssc_capture_rate(0x2c, 48000) == 48000);
    CHECK(codec_policy::ssc_configuration(0x2c, 48000) == 0x0c);
}

TEST_CASE("SSC selects the SEP advertising the requested mode") {
    const codec_policy::SscEndpoint seps[]{{3, 0x28}, {4, 0x18}, {5, 0x0c}};
    const auto standard = codec_policy::select_ssc_endpoint(seps, 3, 48000, Ssc48Mode::Standard);
    const auto hifi = codec_policy::select_ssc_endpoint(seps, 3, 48000, Ssc48Mode::Automatic);
    const auto low = codec_policy::select_ssc_endpoint(seps, 3, 44100, Ssc48Mode::Automatic);
    CHECK(standard.seid == 4);
    CHECK(standard.configuration == 0x18);
    CHECK(hifi.seid == 5);
    CHECK(hifi.configuration == 0x0c);
    CHECK(low.seid == 3);
    CHECK(low.configuration == 0x28);
    CHECK(codec_policy::select_ssc_endpoint(seps, 2, 48000, Ssc48Mode::HiFi).seid == 0);
}

TEST_CASE("The tested first-generation Buds profile does not affect newer models") {
    CHECK(codec_policy::buds_pro_44k_profile("SM-R190"));
    CHECK(codec_policy::buds_pro_44k_profile("Galaxy Buds Pro (34F2)"));
    CHECK_FALSE(codec_policy::buds_pro_44k_profile("Galaxy Buds2 Pro"));
    CHECK_FALSE(codec_policy::buds_pro_44k_profile("Galaxy Buds3 Pro"));
    CHECK(codec_policy::automatic_ssc_modes[0].rate == 96000);
    CHECK(codec_policy::automatic_ssc_modes[3].rate == 44100);
}

TEST_CASE("SSC bitrate selection honors negotiated payload MTU and legacy ceilings") {
    using codec_policy::choose_ssc_bitrate;
    using codec_policy::ssc_frame_bytes;
    CHECK(ssc_frame_bytes(192, 44100) + codec_policy::rtp_header_bytes == 496);
    CHECK(ssc_frame_bytes(229, 44100) + codec_policy::rtp_header_bytes == 588);
    CHECK(ssc_frame_bytes(250, 44100) + codec_policy::rtp_header_bytes == 628);
    CHECK(ssc_frame_bytes(256, 44100) + codec_policy::rtp_header_bytes == 642);
    CHECK(choose_ssc_bitrate(44100, 484, true, false, SscBitrateMode::Automatic, 0, false).kbps == 192);
    CHECK(choose_ssc_bitrate(44100, 483, true, false, SscBitrateMode::Automatic, 0, false).kbps == 128);
    CHECK(choose_ssc_bitrate(44100, 700, true, false, SscBitrateMode::Manual, 256, true).kbps == 192);
    CHECK(choose_ssc_bitrate(48000, 630, false, false, SscBitrateMode::Quality, 0, true).kbps == 256);
    CHECK(choose_ssc_bitrate(48000, 629, false, false, SscBitrateMode::Quality, 0, true).kbps == 229);
    CHECK(choose_ssc_bitrate(48000, 700, false, true, SscBitrateMode::Quality, 0, true).kbps == 128);
    CHECK(choose_ssc_bitrate(96000, 330, false, false, SscBitrateMode::Automatic, 0, false).kbps == 291);
    CHECK(choose_ssc_bitrate(96000, 174, false, false, SscBitrateMode::Stability, 0, false).kbps == 152);
    CHECK(choose_ssc_bitrate(44100, 244, true, false, SscBitrateMode::Automatic, 0, false).kbps == 88);
    CHECK(choose_ssc_bitrate(96000, 300, false, false, SscBitrateMode::Automatic, 0, false).kbps == 152);
    CHECK(choose_ssc_bitrate(44100, 0, false, false, SscBitrateMode::Automatic, 0, false).kbps == 0);
}
