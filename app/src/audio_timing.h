// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>
#include <utility>

namespace audio_timing {
inline constexpr uint64_t stats_interval_ms = 250;

// Convert full-scale Q31 only at the signed-16-bit encoder boundary.
inline int16_t quantize_s16(int32_t sample) {
    const int64_t widened = sample;
    const auto rounded = widened < 0 ? -((-widened + 32768) / 65536) : (widened + 32768) / 65536;
    return static_cast<int16_t>(std::clamp<int64_t>(rounded, -32768, 32767));
}

inline float playback_gain(uint32_t percent) {
    const float fraction = std::min(percent, 100u) / 100.0f;
    return fraction * fraction;
}

struct EncodeBucket {
    uint64_t index = 0;
    unsigned count = 0;
    double sum = 0;
    double peak = 0;

    void add(double ms) {
        ++count;
        sum += ms;
        peak = std::max(peak, ms);
    }
    double mean() const {
        return count ? sum / count : 0;
    }
};

template <class Sample>
void normalize_pcm_channels(const Sample *source, Sample *output, uint32_t frames,
                            uint32_t source_channels, uint32_t output_channels) {
    for (uint32_t frame = 0; frame < frames; ++frame)
        for (uint32_t channel = 0; channel < output_channels; ++channel)
            *output++ = source[frame * source_channels + std::min(channel, source_channels - 1)];
}

template <class Sample>
void apply_pcm_gain(Sample *samples, uint32_t frames, uint32_t channels, float target,
                    float step, float &gain) {
    if (target == 1.0f && gain == 1.0f) return;
    for (uint32_t frame = 0; frame < frames; ++frame) {
        if (gain < target)
            gain = std::min(target, gain + step);
        else if (gain > target)
            gain = std::max(target, gain - step);
        for (uint32_t channel = 0; channel < channels; ++channel, ++samples)
            *samples = static_cast<Sample>(static_cast<double>(*samples) * gain);
    }
}

inline float pcm_integer_to_float(const uint8_t *data, unsigned bytes) {
    uint32_t raw = 0;
    for (unsigned i = 0; i < bytes; ++i) raw |= uint32_t(data[i]) << (8 * i);
    const int64_t full = int64_t{1} << (8 * bytes);
    const auto signed_sample = raw >= full / 2 ? int64_t(raw) - full : int64_t(raw);
    return static_cast<float>(signed_sample) / static_cast<float>(full / 2);
}

inline double frame_ms(uint32_t samples, uint32_t rate) {
    return rate ? 1000.0 * samples / rate : 0.0;
}

inline uint32_t queue_span_ms(uint32_t newest, uint32_t oldest, uint32_t rate) {
    return rate ? static_cast<uint32_t>(static_cast<uint64_t>(newest - oldest) * 1000 / rate) : 0;
}

// Track absolute sample deadlines in microseconds, including timestamp wrap.
// Enqueue time is used only for slow clock correction or a real capture gap.
// A late CAN_SEND_NOW callback never changes the origin.
class MediaClock {
public:
    uint64_t due(uint32_t timestamp, uint32_t rate, uint64_t enqueued_us,
                 uint64_t now_us, uint32_t buffer_ms, bool new_segment = false) {
        if (!started_ || new_segment) {
            started_ = true;
            origin_us_ = enqueued_us;
            samples_ = 0;
            last_timestamp_ = timestamp;
            buffer_ms_ = buffer_ms;
            was_overdue_ = false;
        } else if (timestamp != last_timestamp_) {
            samples_ += static_cast<uint32_t>(timestamp - last_timestamp_);
            last_timestamp_ = timestamp;
            // WASAPI samples and QPC are independent clocks. Keep normal capture
            // batching (about 10 ms) out of drift correction.
            const int64_t phase = static_cast<int64_t>(enqueued_us) -
                                  (origin_us_ + elapsed(rate));
            if (phase > 15000) origin_us_ += 25;
            if (phase < -15000) origin_us_ -= 25;
            if (buffer_ms_ != buffer_ms)
                buffer_ms_ += buffer_ms_ < buffer_ms ? 1 : -1;
        }
        const auto target = static_cast<uint64_t>(origin_us_ + elapsed(rate) + 1000 * buffer_ms_);
        const bool overdue = now_us > target + 1000ULL * buffer_ms_;
        if (overdue && !was_overdue_) ++stalls_;
        was_overdue_ = overdue;
        return target;
    }

    uint32_t applied_buffer() const {
        return buffer_ms_;
    }

    uint64_t stalls() const {
        return stalls_;
    }

private:
    int64_t elapsed(uint32_t rate) const {
        return static_cast<int64_t>(samples_ * 1000000 / rate);
    }

    int64_t origin_us_ = 0;
    uint64_t samples_ = 0;
    uint64_t stalls_ = 0;
    uint32_t last_timestamp_ = 0;
    uint32_t buffer_ms_ = 0;
    bool started_ = false;
    bool was_overdue_ = false;
};

// LL has no RTP clock to help the receiver with a catch-up burst. Allow
// one third more than real-time throughput while draining a transient stall.
inline uint64_t ll_min_spacing_us(uint32_t samples, uint32_t rate) {
    return static_cast<uint64_t>(samples) * 750000 / rate;
}

// VVT-1 can return several controller credits together. Bound the
// catch-up burst without changing the regular RTP cadence or queue deadline.
inline uint64_t vvt_ldac_deadline(uint64_t due_us, uint64_t last_send_us,
                                  uint32_t last_samples, uint32_t rate) {
    return last_send_us && rate
               ? std::max(due_us, last_send_us + ll_min_spacing_us(last_samples, rate))
               : due_us;
}

constexpr bool media_allows_volume_control(bool streaming, bool queued_media, int acl_credits) {
    return !streaming || !queued_media || acl_credits > 1;
}

inline bool media_packet_expired(uint64_t now_us, uint64_t enqueued_us, uint32_t buffer_ms) {
    return now_us - enqueued_us > (buffer_ms + 80ULL) * 1000;
}

inline void media_rtp_header(uint8_t *out, uint16_t sequence, uint32_t timestamp,
                             bool marker, uint32_t ssrc) {
    out[0] = 0x80;
    out[1] = marker ? 0xe0 : 0x60;
    out[2] = static_cast<uint8_t>(sequence >> 8);
    out[3] = static_cast<uint8_t>(sequence);
    for (unsigned i = 0; i < 4; ++i) {
        out[4 + i] = static_cast<uint8_t>(timestamp >> (24 - 8 * i));
        out[8 + i] = static_cast<uint8_t>(ssrc >> (24 - 8 * i));
    }
}

// Each input frame produces exactly two output frames across callback boundaries.
template <class Sample>
void upsample_2x(const Sample *input, uint32_t frames, uint32_t channels,
                 std::vector<Sample> &previous, Sample *output) {
    if (!frames) return;
    if (previous.size() != channels) previous.assign(input, input + channels);
    for (uint32_t frame = 0; frame < frames; ++frame) {
        for (uint32_t channel = 0; channel < channels; ++channel) {
            const auto sample = *input++;
            output[channel] = static_cast<Sample>((previous[channel] + sample) * 0.5);
            output[channels + channel] = sample;
            previous[channel] = sample;
        }
        output += 2 * channels;
    }
}

// Keep a five-point window (four 250 ms intervals) for host egress rates.
class TransportRateWindow {
public:
    std::pair<double, double> add(uint64_t now, uint64_t wire, uint64_t payload) {
        samples_[next_] = {now, wire, payload};
        next_ = (next_ + 1) % samples_.size();
        count_ = std::min(count_ + 1, samples_.size());
        const auto &oldest = samples_[count_ < samples_.size() ? 0 : next_];
        if (now <= oldest.tick || wire < oldest.wire || payload < oldest.payload) return {};
        const auto elapsed = static_cast<double>(now - oldest.tick);
        return {8.0 * (wire - oldest.wire) / elapsed, 8.0 * (payload - oldest.payload) / elapsed};
    }

private:
    struct Sample {
        uint64_t tick, wire, payload;
    };
    std::array<Sample, 5> samples_{};
    size_t next_ = 0, count_ = 0;
};

struct EncodeStats {
    double mean = 0;
    double max = 0;
    double p95 = 0;
    double p99 = 0;
    uint64_t exceeded = 0;
};

class EncodeWindow {
public:
    void add(double ms, double budget) {
        values_[position_++ % values_.size()] = ms;
        if (ms > budget) ++exceeded_;
    }

    uint64_t exceeded() const {
        return exceeded_;
    }

    EncodeStats stats() const {
        auto sorted = values_;
        const auto count = std::min(position_, static_cast<uint64_t>(sorted.size()));
        if (!count) return {};
        std::sort(sorted.begin(), sorted.begin() + count);
        double total = 0;
        for (size_t i = 0; i < count; ++i) total += sorted[i];
        return {total / count, sorted[count - 1], sorted[(count * 95 + 99) / 100 - 1],
                sorted[(count * 99 + 99) / 100 - 1], exceeded_};
    }

private:
    std::array<double, 256> values_{};
    uint64_t position_ = 0;
    uint64_t exceeded_ = 0;
};
} // namespace audio_timing
