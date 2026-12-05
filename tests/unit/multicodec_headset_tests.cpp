// SPDX-License-Identifier: MIT
#include "lhdc_encoder.h"
#include "adaptive_wire.h"
#include "connection_session.h"
#include "doctest/doctest.h"
#include "aptx_encoder.h"
#include "ldac_encoder.h"
#include "audio_codec_config.h"
#include "audio_timing.h"
#include "headset_identity.h"
#include <array>

TEST_CASE("aptX modes encode actual PCM with the respective packet widths") {
    for (const auto &spec : aptx::codecs) {
        for (const unsigned rate : {44100u, 48000u}) {
            AptxEncoder encoder(spec.kind);
            REQUIRE(encoder.init(199, EncoderQuality::High, rate, 2));
            const bool hd = spec.kind == AudioCodec::AptxHd;
            std::array<uint8_t, 2048> pcm{};
            std::array<uint8_t, 199> output{};
            for (unsigned i = 0; i < pcm.size(); ++i) pcm[i] = static_cast<uint8_t>(i * 13);
            const auto samples = encoder.get_pcm_frames_per_encode();
            uint32_t size = output.size(), frames = 0;
            REQUIRE(encoder.encode(pcm.data(), samples * (hd ? 8 : 4), output.data(), &size, &frames));
            CHECK(size == samples / 4 * (hd ? 6 : 4));
            CHECK(size <= output.size());
            CHECK(frames == 1);
            CHECK(encoder.get_bitrate_kbps() == rate * (hd ? 12 : 8) / 1000);
        }
    }
}

TEST_CASE("SBC XQ requires the remote dual-channel mode and its selected bitpool") {
    audio_codec_config::SbcCaps cap{2, 3, 4, 1, 1, 1, 2, 53};
    CHECK(audio_codec_config::sbc_xq_bitpool(cap, 44100) == 38);
    CHECK(audio_codec_config::sbc_xq_bitpool(cap, 48000) == 35);
    cap.maximum = 36;
    CHECK(audio_codec_config::sbc_xq_bitpool(cap, 44100) == 0);
    cap.channels = 1;
    CHECK(audio_codec_config::sbc_xq_bitpool(cap, 48000) == 0);
}

TEST_CASE("SM-R190 policy is separate from control probing") {
    CHECK(headset::identify("Galaxy Buds Pro (A123)", true, false).r190_compatibility);
    CHECK_FALSE(headset::identify("Galaxy Buds Pro (A123)", false, false).r190_compatibility);
    CHECK(headset::identify("Renamed", true, true).control == buds::open);
    CHECK(headset::identify("Galaxy Buds2 Pro", true, false).control == buds::open_vendor);
    CHECK_FALSE(headset::identify("Galaxy Buds2 Pro", true, false).r190_compatibility);
    CHECK(headset::identify("AirPods Pro 3", false, false).control == airpods::open);
    CHECK(headset::identify("Renamed", false, false, {0x004c, 0x2027, 1}).control == airpods::open);
    CHECK(headset::identify("Renamed", false, false, {0x004c, 0x2027, 2}).control == 0);
    CHECK(headset::identify("USB Bluetooth DAC", false, false).control == 0);
}

TEST_CASE("AAP battery, charging, noise and wear require valid responses") {
    buds::Status state;
    const uint8_t battery[]{4,0,4,0,4,0,2,4,0,77,1,0,8,0,91,4,0};
    CHECK_FALSE(airpods::update(battery, sizeof(battery) - 1, state));
    CHECK_FALSE(state.valid);
    REQUIRE(airpods::update(battery, sizeof(battery), state));
    CHECK(state.apple);
    CHECK(state.left == 77);
    CHECK(state.right == -1);
    CHECK(state.battery_case == -1);
    CHECK(state.charging[0]);
    const uint8_t noise[]{4,0,4,0,9,0,0x0d,4};
    REQUIRE(airpods::update(noise, sizeof(noise), state));
    CHECK(state.adaptive);
    CHECK(state.noise_mode == 3);
    const uint8_t wear[]{4,0,4,0,6,0,1,0};
    REQUIRE(airpods::update(wear, sizeof(wear), state));
    CHECK(state.wear[0] == 1);
}

TEST_CASE("AAP validates model metadata independently of the advertising name") {
    buds::Status state;
    const uint8_t metadata[]{4,0,4,0,0x1d,0,0,0,0,0,0,'X',0,'A','3','0','4','7',0};
    REQUIRE(airpods::update(metadata, sizeof(metadata), state));
    CHECK(state.model == buds::Model::AirPodsPro2UsbC);
    CHECK((headset::Pnp{0x004c, 0x2027, 1}.apple_model() == buds::Model::AirPodsPro3));
}

TEST_CASE("Adaptive requires an R2 48 kHz stereo capability and emits its RTP header") {
    auto config = adaptive::capabilities;
    CHECK(adaptive::stereo_mode(config.data(), config.size()) == 2);
    CHECK(adaptive::advertised(config.data(), 30));
    CHECK(adaptive::stereo_mode(config.data(), 30) == 2);
    CHECK(adaptive::stereo_mode(config.data(), 26) == 2);
    CHECK(adaptive::stereo_mode(config.data(), 25) == 0);
    std::array<uint8_t, 44> extended{};
    std::copy(config.begin(), config.end(), extended.begin());
    extended[43] = 0x99;
    CHECK(adaptive::stereo_mode(extended.data(), extended.size()) == 2);
    std::array<uint8_t, adaptive::max_capability_size> negotiated{};
    CHECK(adaptive::configuration({3, 2, static_cast<uint8_t>(extended.size())}, negotiated) == 44);
    CHECK(std::equal(config.begin(), config.begin() + 7, negotiated.begin()));
    CHECK(negotiated[7] == 2);
    CHECK(negotiated[26] == 2);
    CHECK(negotiated[43] == 0);
    CHECK(adaptive::configuration({3, 8, 26}, negotiated) == 27);
    CHECK(negotiated[7] == 8);
    CHECK(adaptive::configuration({3, 2, 196}, negotiated) == 0);
    const uint8_t wrong_endian[]{0, 0, 0, 0xd7, 0, 0xad};
    CHECK_FALSE(adaptive::advertised(wrong_endian, sizeof(wrong_endian)));
    config[25] = 0;
    CHECK(adaptive::stereo_mode(config.data(), 30) == 0);
    config[25] = 0xaa;
    const uint8_t ldac[]{0x2d, 1, 0, 0, 0xaa, 0, 0x3c, 7};
    CHECK_FALSE(adaptive::advertised(ldac, sizeof(ldac)));
    config[7] = 8;
    CHECK(adaptive::stereo_mode(config.data(), config.size()) == 8);
    config[15] = 0;
    CHECK(adaptive::stereo_mode(config.data(), config.size()) == 0);
    const auto &legacy = adaptive::source_capabilities;
    auto r1 = adaptive::endpoint(3, legacy.data(), legacy.size());
    CHECK(r1.r1);
    CHECK(adaptive::configuration(r1, negotiated) == 40);
    CHECK(negotiated[6] == 0x12);
    CHECK(negotiated[15] == 0);
    CHECK(negotiated[16] == 0xaa);
    std::array<uint8_t, 12> bytes{};
    audio_timing::media_rtp_header(bytes.data(), 0x1234, 2400, false, 0xa3);
    const std::array<uint8_t, 12> expected{0x80, 0x60, 0x12, 0x34, 0, 0, 9, 0x60, 0, 0, 0, 0xa3};
    CHECK(bytes == expected);
}

TEST_CASE("AirPods retain the last reported battery and distinguish settings from wear events") {
    buds::Status status;
    const uint8_t charging[]{4, 0, 4, 0, 4, 0, 1, 8, 1, 75, 5, 1};
    CHECK(airpods::update(charging, sizeof(charging), status));
    CHECK(status.charging[2]);
    CHECK(status.battery_time[2] > 0);
    const uint8_t closed[]{4, 0, 4, 0, 4, 0, 1, 8, 1, 255, 4, 1};
    CHECK(airpods::update(closed, sizeof(closed), status));
    CHECK(status.battery_case == -1);
    CHECK(status.last_battery[2] == 75);
    auto command = airpods::setting(airpods::ear_detection, 1);
    CHECK(airpods::update(command.data(), command.size(), status));
    CHECK(status.ear_detection == 1);
    CHECK(status.wear[0] == -1);
}

TEST_CASE("AirPods optional settings require verified model or observed values") {
    buds::Status status;
    status.model = buds::Model::AirPodsPro3;
    CHECK_FALSE(airpods::can_set_optional(status));
    auto setting = airpods::setting(airpods::allow_noise_off, 2);
    CHECK(airpods::update(setting.data(), setting.size(), status));
    CHECK(status.allow_noise_off == 0);
    CHECK(airpods::can_set_optional(status));
    CHECK(status.personalized_volume == -1);
}

TEST_CASE("Bluetooth signaling admits the selected peer and rejects stale sessions") {
    using namespace connection_session;
    CHECK(classify_signaling(0, 4, true, true, true, false) == SignalingEvent::Outgoing);
    CHECK(classify_signaling(0, 4, true, false, false, true) == SignalingEvent::Incoming);
    CHECK(classify_signaling(0, 4, true, true, false, true) == SignalingEvent::Reject);
    CHECK(classify_signaling(5, 4, false, false, true, true) == SignalingEvent::Ignore);
    CHECK(classify_signaling(5, 4, true, false, true, true) == SignalingEvent::Reject);
    CHECK(classify_signaling(5, 5, false, false, true, false) == SignalingEvent::Current);
    CHECK(classify_signaling(0, 4, true, false, false, false) == SignalingEvent::Reject);
    CHECK(accepts_media_event(5, 3, 5, 3));
    CHECK_FALSE(accepts_media_event(5, 3, 4, 3));
    CHECK_FALSE(accepts_media_event(5, 3, 5, 2));
    CHECK_FALSE(accepts_media_event(0, 0, 0, 0));
    CHECK(current_generation(10, 10));
    CHECK_FALSE(current_generation(11, 10));
}

TEST_CASE("Explicit or power-off ACL disconnects wait for the saved headset") {
    for (const uint8_t reason : {0x13, 0x15, 0x16})
        CHECK(connection_session::wait_after_disconnect(reason));
    for (const uint8_t reason : {0x00, 0x08, 0x22})
        CHECK_FALSE(connection_session::wait_after_disconnect(reason));
}

TEST_CASE("AAP noise controls wait for initialization and real capability evidence") {
    buds::Status state;
    state.apple = true;
    state.model = buds::Model::AirPodsPro3;
    CHECK_FALSE(airpods::can_control_noise(state));
    const uint8_t battery[]{4, 0, 4, 0, 4, 0, 2, 4, 0, 77, 1, 0, 8, 0, 91, 4, 0};
    REQUIRE(airpods::update(battery, sizeof(battery), state));
    CHECK_FALSE(airpods::can_control_noise(state));
    state.control_initialized = true;
    CHECK(airpods::can_control_noise(state));
    CHECK(state.noise_mode == -1);
    state.model = buds::Model::Unknown;
    CHECK_FALSE(airpods::can_control_noise(state));
    const auto active_mode = airpods::setting(airpods::listening_mode, 2);
    REQUIRE(airpods::update(active_mode.data(), active_mode.size(), state));
    CHECK(airpods::can_control_noise(state));
    CHECK(airpods::can_set_noise(state, 1));
    CHECK(airpods::can_set_noise(state, 2));
    CHECK_FALSE(airpods::can_set_noise(state, 0));
    CHECK_FALSE(airpods::can_set_noise(state, 3));
    state.noise_mode = 0;
    CHECK(airpods::can_set_noise(state, 0));
    state.allow_noise_off = 0;
    CHECK_FALSE(airpods::can_set_noise(state, 0));
    state.adaptive = true;
    CHECK(airpods::can_set_noise(state, 3));
    CHECK_FALSE(airpods::can_set_noise(state, 4));
}

TEST_CASE("VVT-1 profile requests wait for successful security on the same ACL") {
    CHECK(connection_session::authenticate_before_profile("VVT-1"));
    CHECK(connection_session::authenticate_before_profile("CVJ VVT-1"));
    CHECK_FALSE(connection_session::authenticate_before_profile("AirPods Pro"));
    CHECK_FALSE(connection_session::authenticate_before_profile("My VVT-1 speaker"));
    CHECK(connection_session::authenticated_acl(0x0123, 0x0123, 2, 2, 0));
    CHECK_FALSE(connection_session::authenticated_acl(0x0123, 0x0124, 2, 2, 0));
    CHECK_FALSE(connection_session::authenticated_acl(0x0123, 0x0123, 1, 2, 0));
    CHECK_FALSE(connection_session::authenticated_acl(0x0123, 0x0123, 2, 2, 5));
    CHECK_FALSE(connection_session::authenticated_acl(0xffff, 0xffff, 2, 2, 0));
}

TEST_CASE("L2CAP diagnostics distinguish an actual on-wire security refusal from a local failure") {
    constexpr uint8_t request[]{0x23, 0x21, 12, 0, 8, 0, 1, 0, 2, 4, 4, 0, 0x19, 0, 0x40, 0};
    constexpr uint8_t response[]{0x23, 0x21, 16, 0, 12, 0, 1, 0, 3, 4, 8, 0, 0, 0, 0x40, 0, 3, 0, 0, 0};
    const auto tx = connection_session::l2cap_connection_signal(request, sizeof(request));
    const auto rx = connection_session::l2cap_connection_signal(response, sizeof(response));
    CHECK(tx.handle == 0x0123);
    CHECK(tx.psm == 0x19);
    CHECK(tx.code == 2);
    CHECK(rx.code == 3);
    CHECK(rx.id == tx.id);
    CHECK(rx.source_cid == tx.source_cid);
    CHECK(rx.result == 3);
    for (size_t length = 0; length < sizeof(response); ++length)
        CHECK(connection_session::l2cap_connection_signal(response, length).code == 0);
    auto data = std::array<uint8_t, sizeof(response)>{};
    std::copy_n(response, data.size(), data.begin());
    data[1] = 0x11; // continuation, not the start of an L2CAP PDU
    CHECK(connection_session::l2cap_connection_signal(data.data(), data.size()).code == 0);
    data[1] = 0x21;
    data[6] = 0x40; // dynamic CID media
    CHECK(connection_session::l2cap_connection_signal(data.data(), data.size()).code == 0);
}

TEST_CASE("Validated AirPods Pro battery and wear allow baseline noise commands with unknown current mode") {
    buds::Status state;
    state.pro_family = true;
    state.control_initialized = true;
    const uint8_t battery[]{4, 0, 4, 0, 4, 0, 2, 4, 0, 77, 1, 0, 8, 0, 91, 4, 0};
    CHECK_FALSE(airpods::can_control_noise(state));
    REQUIRE(airpods::update(battery, sizeof(battery), state));
    CHECK(state.noise_mode == -1);
    CHECK(airpods::can_set_noise(state, 1));
    CHECK(airpods::can_set_noise(state, 2));
    CHECK_FALSE(airpods::can_set_noise(state, 0));
    CHECK_FALSE(airpods::can_set_noise(state, 3));
    state.pro_family = false;
    CHECK_FALSE(airpods::can_control_noise(state));
    const uint8_t wear[]{4, 0, 4, 0, 6, 0, 0, 1};
    REQUIRE(airpods::update(wear, sizeof(wear), state));
    CHECK(state.wear_received);
    CHECK_FALSE(airpods::can_control_noise(state));
    state.pro_family = true;
    CHECK(airpods::can_control_noise(state));
}

TEST_CASE("VVT-1 receiver signaling can win before the bounded outgoing fallback") {
    using connection_session::SignalingEvent;
    CHECK_FALSE(connection_session::peer_profile_wait_elapsed(499));
    CHECK(connection_session::peer_profile_wait_elapsed(500));
    CHECK(connection_session::classify_signaling(0, 7, true, true, true, false) == SignalingEvent::Outgoing);
    CHECK(connection_session::classify_signaling(7, 8, true, false, true, true) == SignalingEvent::Reject);
    CHECK(connection_session::classify_signaling(0, 7, true, false, false, true) == SignalingEvent::Incoming);
    CHECK(connection_session::accepts_media_event(7, 1, 7, 1));
    CHECK_FALSE(connection_session::accepts_media_event(7, 1, 8, 1));
}

TEST_CASE("VVT-1 trace uses registered codec IDs and lacks our Adaptive vendor ID pair") {
    const uint8_t ldac_cap[]{0x2d, 0x01, 0, 0, 0xaa, 0, 0x3c, 0x07};
    const uint8_t alt_ll[]{0xd7, 0, 0, 0, 0x02, 0, 0x32, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK((ldac_cap[0] | ldac_cap[1] << 8) == ldac::vendor);
    CHECK(ldac_cap[4] == ldac::codec);
    CHECK((ldac_cap[6] & ldac::rate_bit(48000)) != 0);
    CHECK((ldac_cap[7] & ldac::stereo) != 0);
    CHECK(adaptive::stereo_mode(alt_ll, sizeof(alt_ll)) == 0);
}

TEST_CASE("VVT-1 vendor capabilities preserve aptX, HD and both extended LL endpoints") {
    const uint8_t standard[]{0x4f, 0, 0, 0, 1, 0, 0x32};
    const uint8_t hd[]{0xd7, 0, 0, 0, 0x24, 0, 0x32, 0, 0, 0, 0};
    const uint8_t ll[]{0x0a, 0, 0, 0, 2, 0, 0x32, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t ll_alt[]{0xd7, 0, 0, 0, 2, 0, 0x32, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    const uint8_t ldac_cap[]{0x2d, 1, 0, 0, 0xaa, 0, 0x3c, 7};
    aptx::Endpoint endpoint{};
    REQUIRE(aptx::parse_endpoint(5, standard, sizeof(standard), endpoint));
    CHECK(endpoint.wire.kind == AudioCodec::Aptx);
    CHECK((endpoint.rates & aptx::rate_bit(44100)) != 0);
    REQUIRE(aptx::parse_endpoint(7, hd, sizeof(hd), endpoint));
    CHECK(endpoint.wire.kind == AudioCodec::AptxHd);
    CHECK((endpoint.rates & aptx::rate_bit(48000)) != 0);
    for (const auto *caps : {ll, ll_alt}) {
        REQUIRE(aptx::parse_endpoint(6, caps, sizeof(ll), endpoint));
        CHECK(endpoint.wire.kind == AudioCodec::AptxLl);
        CHECK(endpoint.wire.length == 17);
        CHECK_FALSE(aptx::parse_endpoint(6, caps, sizeof(ll) - 1, endpoint));
        CHECK(adaptive::stereo_mode(caps, sizeof(ll)) == 0);
    }
    CHECK_FALSE(aptx::parse_endpoint(10, ldac_cap, sizeof(ldac_cap), endpoint));
}


TEST_CASE("aptX LL builds extended sink levels without advertising backchannel and fits 7.5 ms raw packets") {
    uint8_t extension[]{0x0a, 0, 0, 0, 2, 0, 0x32, 3, 0, 0, 0, 0xe8, 3, 0, 0, 0, 0};
    aptx::Endpoint endpoint{};
    REQUIRE(aptx::parse_endpoint(6, extension, sizeof(extension), endpoint));
    uint8_t config[10]{};
    aptx::ll_configuration(endpoint, config);
    const uint8_t expected[]{2, 0, 14, 1, 0xe8, 3, 50, 1, 14, 1};
    CHECK(std::equal(std::begin(config), std::end(config), std::begin(expected)));
    extension[7] = 1;
    REQUIRE(aptx::parse_endpoint(6, extension, 8, endpoint));
    aptx::ll_configuration(endpoint, config);
    CHECK(config[0] == 0);

    for (auto rate : {44100u, 48000u}) {
        AptxEncoder ll(AudioCodec::AptxLl), standard(AudioCodec::Aptx);
        const auto limit = rate == 44100 ? 328 : 360;
        CHECK(aptx::packet_samples(AudioCodec::AptxLl, rate, 667) == limit);
        REQUIRE(ll.init(128, EncoderQuality::High, rate, 2));
        REQUIRE(standard.init(128, EncoderQuality::High, rate, 2));
        std::array<uint8_t, 128 * 4> pcm{};
        for (unsigned i = 0; i < 128; ++i) {
            pcm[4 * i + 1] = uint8_t(i + 64);
            pcm[4 * i + 3] = uint8_t(i);
        }
        std::array<uint8_t, 128> raw{}, reference{};
        uint32_t size = raw.size(), ref_size = reference.size(), frames = 0;
        REQUIRE(ll.encode(pcm.data(), pcm.size(), raw.data(), &size, &frames));
        REQUIRE(standard.encode(pcm.data(), pcm.size(), reference.data(), &ref_size, &frames));
        CHECK(raw == reference);
        REQUIRE(ll.init(128, EncoderQuality::High, rate, 2));
        size = raw.size();
        REQUIRE(ll.encode(pcm.data(), pcm.size(), raw.data(), &size, &frames));
        CHECK(raw == reference);
    }
}

TEST_CASE("Retry sends the same RTP sequence; the AAC marker stays on the last fragment") {
    std::array<uint8_t, 12> initial{}, retry{}, final{};
    audio_timing::media_rtp_header(initial.data(), 0xffff, 1024, false, 0x11223344);
    audio_timing::media_rtp_header(retry.data(), 0xffff, 1024, false, 0x11223344);
    audio_timing::media_rtp_header(final.data(), 0, 1024, true, 0x11223344);
    CHECK(initial == retry);
    CHECK(initial[1] == 0x60);
    CHECK(final[1] == 0xe0);
    CHECK(std::equal(initial.begin() + 4, initial.end(), final.begin() + 4));
}

TEST_CASE("LHDC V5 produces bounded native media for advertised PCM modes") {
    CHECK(lhdc::version_bit(0x53a, 0x4c32) == 1);
    CHECK(lhdc::version_bit(0x53a, 0x4c33) == 2);
    CHECK(lhdc::version_bit(0x53a, 0x4c35) == 4);
    CHECK(lhdc::version_bit(0xd7, 0x4c35) == 0);
    auto no_5ms = lhdc::capabilities;
    no_5ms[8] = 0x01;
    lhdc::Endpoint unsupported{};
    CHECK_FALSE(lhdc::parse_v5(3, no_5ms.data(), no_5ms.size(), unsupported));
    for (uint32_t rate : {44100u, 48000u}) for (const auto bits : {uint8_t{2}, uint8_t{4}}) {
        auto peer = lhdc::capabilities;
        peer[7] = 0x10 | bits;
        lhdc::Endpoint endpoint{};
        REQUIRE(lhdc::parse_v5(3, peer.data(), peer.size(), endpoint));
        CHECK_FALSE(lhdc::parse_v5(3, peer.data(), peer.size() - 1, endpoint));
        const auto config = lhdc::configuration(endpoint, rate);
        CHECK(config[6] == lhdc::rate_bit(rate));
        CHECK(config[7] == (0x10 | bits));
        LhdcEncoder encoder(config[7]);
        CHECK_FALSE(encoder.init(301, EncoderQuality::High, rate, 2));
        REQUIRE(encoder.init(679, EncoderQuality::High, rate, 2));
        const auto samples = encoder.get_pcm_frames_per_encode();
        REQUIRE(samples > 0);
        std::vector<uint8_t> pcm(samples * (bits == 2 ? 8 : 4));
        std::array<uint8_t, 679> payload{};
        unsigned sent = 0;
        for (unsigned i = 0; i < 100; ++i) {
            uint32_t size = payload.size(), frames = 0;
            REQUIRE(encoder.encode(pcm.data(), pcm.size(), payload.data(), &size, &frames));
            CHECK(size + lhdc::payload_header <= 679);
            if (size) {
                CHECK(frames > 0);
                CHECK(lhdc::packet_flags(frames) == frames * 4);
                sent += frames;
            }
        }
        CHECK(sent > 80);
    }
}
