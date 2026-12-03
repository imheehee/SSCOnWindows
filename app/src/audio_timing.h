// SPDX-License-Identifier: MIT
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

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

inline bool ldac_backlog_full(uint32_t newest, uint32_t oldest, uint32_t rate, uint32_t buffer_ms) {
    return queue_span_ms(newest, oldest, rate) >= buffer_ms + 40;
}

inline bool ldac_packet_expired(uint64_t age_ms, uint32_t buffer_ms) {
    return age_ms > buffer_ms + 80;
}

inline bool media_credit_wait_expired(uint64_t waited_ms) {
    return waited_ms >= 100;
}

// Clock from RTP sample counts, retaining fractional milliseconds over time.
inline bool aac_backlog_full(uint32_t newest, uint32_t oldest, uint32_t rate, uint32_t buffer_ms) {
    return rate && static_cast<uint64_t>(newest - oldest) * 1000 >=
                       static_cast<uint64_t>(rate) * (buffer_ms + 80u);
}

class MediaClock {
public:
    uint64_t due(uint32_t timestamp, uint32_t rate, uint64_t now, uint32_t buffer_ms, bool rebase_after_stall = true) {
        if (!started_) {
            started_ = true;
            base_ms_ = now + buffer_ms;
            buffer_ms_ = buffer_ms;
            last_timestamp_ = timestamp;
        }
        samples_ += static_cast<uint32_t>(timestamp - last_timestamp_);
        last_timestamp_ = timestamp;
        // Move the playout origin gradually so a shorter buffer does not burst
        // already queued audio and a longer buffer does not insert a large gap.
        if (timestamp != previous_timestamp_) {
            if (buffer_ms_ < buffer_ms) {
                ++base_ms_;
                ++buffer_ms_;
            } else if (buffer_ms_ > buffer_ms && base_ms_ > 0) {
                --base_ms_;
                --buffer_ms_;
            }
            previous_timestamp_ = timestamp;
        }
        auto target = base_ms_ + samples_ * 1000 / rate;
        // After an actual stall, restart the schedule without a catch-up burst.
        const bool overdue = now > target + buffer_ms;
        if (overdue && rebase_after_stall) {
            base_ms_ += now - target;
            target = now;
            ++stalls_;
        } else if (overdue && !was_overdue_) {
            ++stalls_;
        }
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
    uint64_t base_ms_ = 0;
    uint64_t samples_ = 0;
    uint64_t stalls_ = 0;
    uint32_t last_timestamp_ = 0;
    uint32_t previous_timestamp_ = 0;
    uint32_t buffer_ms_ = 0;
    bool started_ = false;
    bool was_overdue_ = false;
};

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
