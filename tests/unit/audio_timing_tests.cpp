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
            const auto elapsed = samples * 1000 / rate;
            REQUIRE(clock.due(base + static_cast<uint32_t>(samples), rate, elapsed, 40) == elapsed + 40);
        }
        CHECK(clock.stalls() == 0);
    }
}

TEST_CASE("Playout recovers from a stall without replaying the prior schedule") {
    audio_timing::MediaClock clock;
    CHECK(clock.due(0, 48000, 1000, 40) == 1040);
    CHECK(clock.due(864, 48000, 1200, 40) == 1200);
    CHECK(clock.due(1728, 48000, 1201, 40) == 1218);
    CHECK(clock.stalls() == 1);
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
    CHECK(clock.due(0, 48000, 1000, 40) == 1040);
    CHECK(clock.due(480, 48000, 1000, 20) == 1049);
    CHECK(clock.applied_buffer() == 39);
    CHECK(clock.due(480, 48000, 1004, 20) == 1049);
    CHECK(clock.due(960, 48000, 1008, 50) == 1060);
    CHECK(clock.applied_buffer() == 40);
}

TEST_CASE("AAC deadline survives a blocked link and backlog is bounded in samples") {
    audio_timing::MediaClock clock;
    CHECK(clock.due(0, 48000, 100, 40, false) == 140);
    CHECK(clock.due(1024, 48000, 300, 40, false) == 161);
    CHECK(clock.due(2048, 48000, 301, 40, false) == 182);
    CHECK_FALSE(audio_timing::aac_backlog_full(5 * 1024, 0, 48000, 40));
    CHECK(audio_timing::aac_backlog_full(6 * 1024, 0, 48000, 40));
    CHECK(audio_timing::aac_backlog_full(6 * 1024 - 100, UINT32_MAX - 99, 44100, 40));
}

TEST_CASE("AAC boundary quantizes signed Q31 without wrapping peaks") {
    CHECK(audio_timing::quantize_s16(INT32_MAX) == 32767);
    CHECK(audio_timing::quantize_s16(INT32_MIN) == -32768);
    CHECK(audio_timing::quantize_s16(32767) == 0);
    CHECK(audio_timing::quantize_s16(32768) == 1);
    CHECK(audio_timing::quantize_s16(-32768) == -1);
    CHECK(audio_timing::quantize_s16(65536 * 1200) == 1200);
}

TEST_CASE("LDAC queue is measured in samples and recovers a late send without moving the clock") {
    CHECK_FALSE(audio_timing::ldac_backlog_full(3839, 0, 48000, 40));
    CHECK(audio_timing::ldac_backlog_full(3840, 0, 48000, 40));
    CHECK(audio_timing::queue_span_ms(3830, UINT32_MAX - 9, 48000) == 80);
    CHECK_FALSE(audio_timing::media_credit_wait_expired(99));
    CHECK(audio_timing::media_credit_wait_expired(100));
    CHECK_FALSE(audio_timing::ldac_packet_expired(120, 40));
    CHECK(audio_timing::ldac_packet_expired(121, 40));
    audio_timing::MediaClock clock;
    CHECK(clock.due(0, 48000, 100, 40, false) == 140);
    CHECK(clock.due(256, 48000, 250, 40, false) == 145);
    CHECK(clock.due(512, 48000, 251, 40, false) == 150);
    CHECK(clock.stalls() == 1);
}
