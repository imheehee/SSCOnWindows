#include "doctest/doctest.h"
#include "audio_codec_config.h"
#include "audio_timing.h"

TEST_CASE("SSC deadline follows actual frame samples and sample rate") {
    audio_timing::EncodeWindow window;
    for (unsigned i = 1; i <= 100; ++i) window.add(i, 95);
    const auto stats = window.stats();
    CHECK(stats.mean == 50.5);
    CHECK(stats.max == 100.0);
    CHECK(stats.p95 == 95.0);
    CHECK(stats.p99 == 99.0);
    CHECK(stats.exceeded == 5);
    CHECK(audio_timing::frame_ms(864, 44100) > 18.69);
    CHECK(audio_timing::frame_ms(864, 48000) == 18.0);
}

TEST_CASE("RTP clock preserves 44.1 and 48 kHz over an hour, including wrap") {
    for (uint32_t rate : {44100u, 48000u}) {
        audio_timing::MediaClock clock;
        const uint32_t base = UINT32_MAX - 1000;
        for (uint64_t samples = 0; samples < uint64_t(rate) * 3600; samples += 864) {
            const auto elapsed = samples * 1000000 / rate;
            REQUIRE(clock.due(base + static_cast<uint32_t>(samples), rate, elapsed, elapsed, 40) == elapsed + 40000);
        }
        CHECK(clock.stalls() == 0);
    }
}

TEST_CASE("A late callback cannot move the media clock; an actual PCM gap can") {
    audio_timing::MediaClock clock;
    CHECK(clock.due(0, 48000, 1000000, 1000000, 40) == 1040000);
    CHECK(clock.due(864, 48000, 1018000, 1200000, 40) == 1058000);
    CHECK(clock.due(1728, 48000, 1036000, 1201000, 40) == 1076000);
    CHECK(clock.stalls() == 1);
    CHECK(clock.due(2592, 48000, 1550000, 1550000, 40, true) == 1590000);
    CHECK(clock.due(3456, 48000, 1568000, 1568000, 40) == 1608000);
}

TEST_CASE("Upsampling is invariant across capture callback boundaries") {
    const int16_t input[]{100, -100, 200, -200, 300, -300};
    int16_t whole[12]{}, split[12]{};
    std::vector<int16_t> previous;
    audio_timing::upsample_2x(input, 3, 2, previous, whole);
    previous.clear();
    audio_timing::upsample_2x(input, 1, 2, previous, split);
    audio_timing::upsample_2x(input + 2, 2, 2, previous, split + 4);
    CHECK(std::equal(whole, whole + 12, split));
    CHECK(split[10] == 300);
    CHECK(split[11] == -300);
}

TEST_CASE("AAC and SBC capabilities are matched on a single audio SEP") {
    using namespace audio_codec_config;
    const AacCaps aac48{2, 0x20, 0x04, 0x008, 160000};
    const AacCaps aac44{3, 0x40, 0x08, 0x010, 0};
    CHECK(aac_object(aac48, 48000, 2) == 2);
    CHECK(aac_object(aac48, 44100, 2) == 0);
    CHECK(aac_object(aac44, 44100, 2) == 0);
    CHECK(aac_object(aac44, 44100, 1) == 1);
    CHECK(aac_bitrate(aac48, 192000) == 160000);
    const SbcCaps sbc{4, 3, 1, 1, 1, 1, 10, 40};
    CHECK(sbc_mode(sbc, 48000, 2) == 4);
    CHECK(sbc_mode(sbc, 44100, 1) == 0);
    CHECK(sbc_bitpool(sbc, 53) == 40);
}

TEST_CASE("A large AAC access unit fits by fragmenting across the media MTU") {
    using audio_codec_config::aac_fragment_count;
    CHECK(aac_fragment_count(679, 679) == 1);
    CHECK(aac_fragment_count(680, 679) == 2);
    CHECK(aac_fragment_count(0, 679) == 0);
    CHECK(aac_fragment_count(680, 0) == 0);
}

TEST_CASE("WASAPI integer PCM containers convert to normalized float") {
    const uint8_t pcm24[]{0, 0, 0x80, 0, 0, 0x40};
    const uint8_t pcm32[]{0, 0, 0, 0xc0, 0, 0, 0, 0x40};
    CHECK(audio_timing::pcm_integer_to_float(pcm24, 3) == -1.0f);
    CHECK(audio_timing::pcm_integer_to_float(pcm24 + 3, 3) == 0.5f);
    CHECK(audio_timing::pcm_integer_to_float(pcm32, 4) == -0.5f);
    CHECK(audio_timing::pcm_integer_to_float(pcm32 + 4, 4) == 0.5f);
}

TEST_CASE("A brief encoder spike survives a stats bucket") {
    audio_timing::EncodeBucket samples{42};
    for (int i = 0; i < 11; ++i) samples.add(1.0);
    samples.add(25.0);
    CHECK(samples.count == 12);
    CHECK(samples.peak == 25.0);
    CHECK(samples.mean() == 3.0);
}

TEST_CASE("PCM gain transitions smoothly with identical stereo channel gain") {
    int16_t samples[]{30000, -30000, 30000, -30000, 30000, -30000, 30000, -30000};
    float gain = 1.0f;
    audio_timing::apply_pcm_gain(samples, 4, 2, 0.0f, 0.25f, gain);
    CHECK(samples[0] == 22500);
    CHECK(samples[1] == -22500);
    CHECK(samples[6] == 0);
    CHECK(samples[7] == 0);
    CHECK(gain == 0);
}

TEST_CASE("A negotiated stereo stream repeats mono samples and preserves interleaving") {
    const int16_t mono[]{3, -12, 47};
    int16_t stereo[6]{};
    audio_timing::normalize_pcm_channels(mono, stereo, 3, 1, 2);
    const int16_t expected[]{3, 3, -12, -12, 47, 47};
    CHECK(std::equal(stereo, stereo + 6, expected));
    const int32_t surround[]{12, -3, 44, -8, 22, 5};
    int32_t pair[4]{};
    audio_timing::normalize_pcm_channels(surround, pair, 2, 3, 2);
    CHECK(pair[0] == 12);
    CHECK(pair[1] == -3);
    CHECK(pair[2] == -8);
    CHECK(pair[3] == 22);
}

TEST_CASE("Playback volume has a continuous monotonic attenuation curve") {
    const unsigned percentages[]{0, 1, 5, 10, 25, 50, 75, 100};
    const double gains[]{0.0, .0001, .0025, .01, .0625, .25, .5625, 1.0};
    for (unsigned i = 0; i < 8; ++i) {
        const auto gain = audio_timing::playback_gain(percentages[i]);
        CHECK(gain == doctest::Approx(gains[i]));
        int32_t pcm[]{268435456, -268435456};
        float steady = gain;
        audio_timing::apply_pcm_gain(pcm, 1, 2, gain, 0.01f, steady);
        CHECK(double(pcm[0]) / 536870912.0 == doctest::Approx(gains[i] / 2).epsilon(0.00001));
        CHECK(pcm[0] == -pcm[1]);
    }
    CHECK(audio_timing::playback_gain(120) == 1.0f);
}

TEST_CASE("Playout buffer changes gradually for each queued timestamp") {
    audio_timing::MediaClock clock;
    CHECK(clock.due(0, 48000, 1000000, 1000000, 40) == 1040000);
    CHECK(clock.due(480, 48000, 1000000, 1000000, 20) == 1049000);
    CHECK(clock.applied_buffer() == 39);
    CHECK(clock.due(480, 48000, 1000000, 1004000, 20) == 1049000);
    CHECK(clock.due(960, 48000, 1008000, 1008000, 50) == 1060000);
    CHECK(clock.applied_buffer() == 40);
}

TEST_CASE("Fragments on the same RTP timestamp share one deadline") {
    audio_timing::MediaClock clock;
    CHECK(clock.due(0, 48000, 100000, 100000, 40) == 140000);
    CHECK(clock.due(1024, 48000, 122000, 175000, 40) == 161333);
    CHECK(clock.due(1024, 48000, 122000, 177000, 40) == 161333);
    CHECK(clock.due(2048, 48000, 142000, 177000, 40) == 182666);
}

TEST_CASE("AAC boundary quantizes signed Q31 without wrapping peaks") {
    CHECK(audio_timing::quantize_s16(INT32_MAX) == 32767);
    CHECK(audio_timing::quantize_s16(INT32_MIN) == -32768);
    CHECK(audio_timing::quantize_s16(32767) == 0);
    CHECK(audio_timing::quantize_s16(32768) == 1);
    CHECK(audio_timing::quantize_s16(-32768) == -1);
    CHECK(audio_timing::quantize_s16(65536 * 1200) == 1200);
}

TEST_CASE("Media deadlines use enqueue age and queue span follows RTP wrap") {
    CHECK(audio_timing::queue_span_ms(3830, UINT32_MAX - 9, 48000) == 80);
    CHECK_FALSE(audio_timing::media_packet_expired(220000, 100000, 40));
    CHECK(audio_timing::media_packet_expired(220001, 100000, 40));
}

TEST_CASE("Ten minutes of batched PCM and periodic callback delays do not accumulate media latency") {
    // A 10 ms capture producer, first encode/payload sizes from each codec,
    // 150 ppm capture clock skew, and periodic 55 ms consumer interruptions.
    struct Case { unsigned rate, samples, buffer; };
    for (const auto test : {Case{44100,864,40}, Case{48000,256,40}, Case{48000,360,20},
                            Case{48000,1024,40}, Case{96000,512,40}, Case{48000,1200,40}}) {
        audio_timing::MediaClock clock;
        uint64_t sent_at = 0, sent_samples = 0, max_latency = 0;
        for (uint64_t ts = 0; ts + test.samples <= uint64_t(test.rate) * 600; ts += test.samples) {
            const auto nominal = ts * 1000000 / test.rate;
            const auto producer_us = nominal - nominal * 150 / 1000000;
            const auto arrived = (producer_us / 10000 + 1) * 10000;
            const auto scheduled = clock.due(static_cast<uint32_t>(ts), test.rate, arrived,
                                             std::max(arrived, sent_at), test.buffer);
            REQUIRE(scheduled + 26000 >= arrived + test.buffer * 1000);
            REQUIRE(scheduled <= arrived + test.buffer * 1000 + 26000);
            const auto outage = scheduled % 10000000 < 55000 && scheduled >= 10000000
                ? scheduled / 10000000 * 10000000 + 55000 : 0;
            sent_at = std::max({sent_at, arrived, scheduled, outage}) + 500;
            max_latency = std::max(max_latency, sent_at - arrived);
            sent_samples += test.samples;
        }
        CHECK(sent_samples == uint64_t(test.rate) * 600 / test.samples * test.samples);
        CHECK(max_latency <= test.buffer * 1000 + 85000);
    }
}

TEST_CASE("Rolling egress rate smooths burst sends without reporting the encoder target") {
    audio_timing::TransportRateWindow window;
    window.add(1000, 0, 0);
    window.add(1250, 33000, 30000);
    window.add(1500, 65000, 60000);
    window.add(1750, 95000, 90000);
    const auto [wire, payload] = window.add(2000, 126000, 123750);
    CHECK(wire == 1008.0);
    CHECK(payload == 990.0);
}


TEST_CASE("Raw aptX LL converges after a stalled link without back-to-back packets") {
    for (const auto rate : {44100u, 48000u}) {
        const uint32_t samples = rate == 44100 ? 328 : 360;
        const auto spacing = audio_timing::ll_min_spacing_us(samples, rate);
        REQUIRE(spacing >= 5500);
        REQUIRE(spacing <= 5625);
        uint64_t last = 0;
        for (uint64_t seq = 0; seq < 600ULL * rate / samples; ++seq) {
            const auto due = seq * samples * 1000000 / rate;
            const auto stall = (due % 10000000 < 55000 && due >= 10000000)
                ? due / 10000000 * 10000000 + 55000 : 0;
            const auto sent = std::max({due, last + spacing, stall});
            REQUIRE(sent - last >= spacing);
            REQUIRE(sent <= due + 61000);
            last = sent;
        }
    }
}


TEST_CASE("VVT-1 keeps regular LDAC cadence and spaces catch-up packets") {
    CHECK(audio_timing::vvt_ldac_deadline(10000, 0, 256, 48000) == 10000);
    CHECK(audio_timing::vvt_ldac_deadline(15333, 10000, 256, 48000) == 15333);
    CHECK(audio_timing::vvt_ldac_deadline(11000, 10000, 256, 48000) == 14000);
    CHECK(audio_timing::vvt_ldac_deadline(11000, 10000, 0, 0) == 11000);
}

TEST_CASE("Volume control gives the last ACL credit to queued audio") {
    CHECK_FALSE(audio_timing::media_allows_volume_control(true, true, 0));
    CHECK_FALSE(audio_timing::media_allows_volume_control(true, true, 1));
    CHECK(audio_timing::media_allows_volume_control(true, true, 2));
    CHECK(audio_timing::media_allows_volume_control(true, false, 0));
    CHECK(audio_timing::media_allows_volume_control(false, true, 0));
}
