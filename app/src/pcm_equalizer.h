// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>

namespace pcm_eq {
inline constexpr std::array<int, 10> frequencies{31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
inline constexpr double pi = 3.14159265358979323846;
struct Settings {
    bool enabled = false;
    int preamp = 0;
    std::array<int, 10> bands{};
};
struct Peak {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
};
inline Peak peak(double rate, int hz, int gain) {
    if (!gain || hz >= rate * .49) return {};
    const double angle = 2 * pi * hz / rate;
    const double a = std::pow(10., gain / 40.);
    const double alpha = std::sin(angle) / (2 * 1.4);
    const double mid = -2 * std::cos(angle), denom = 1 + alpha / a;
    return {(1 + alpha * a) / denom, mid / denom, (1 - alpha * a) / denom,
            mid / denom, (1 - alpha / a) / denom};
}
inline int headroom(const Settings &s, unsigned rate) {
    int boosts = 0;
    for (size_t i = 0; i < frequencies.size(); ++i)
        if (frequencies[i] < rate * .49) boosts += std::max(0, s.bands[i]);
    return std::min(s.preamp, -boosts);
}
inline double response(const Settings &s, unsigned rate, double hz, bool include_preamp = true) {
    if (!s.enabled) return 0;
    const auto z = std::polar(1., -2 * pi * hz / rate);
    double db = include_preamp ? headroom(s, rate) : 0;
    for (size_t i = 0; i < frequencies.size(); ++i) {
        const auto p = peak(rate, frequencies[i], s.bands[i]);
        db += 20 * std::log10(std::abs((p.b0 + p.b1 * z + p.b2 * z * z) /
                                       (1. + p.a1 * z + p.a2 * z * z)));
    }
    return db;
}

class Processor {
public:
    void configure(const Settings &s, unsigned rate) {
        if (rate == rate_ && s.enabled == config_.enabled && s.preamp == config_.preamp && s.bands == config_.bands)
            return;
        rate_ = rate;
        config_ = s;
        for (size_t i = 0; i < target_.size(); ++i)
            target_[i] = s.enabled ? peak(rate, frequencies[i], s.bands[i]) : Peak{};
        gain_target_ = s.enabled ? std::pow(10., headroom(s, rate) / 20.) : 1.;
        mix_target_ = s.enabled ? 1. : 0.;
        remaining_ = std::max(1u, rate / 50);
    }

    uint64_t clipped_samples() const {
        return clipped_samples_;
    }

    template <typename Sample>
    void process(Sample *pcm, unsigned frames, unsigned channels, double full_scale) {
        if ((!mix_ && !mix_target_) || channels > 2) return;
        for (unsigned i = 0; i < frames; ++i) {
            if (remaining_) {
                const auto blend = [n = remaining_](double &value, double destination) {
                    value += (destination - value) / n;
                };
                blend(gain_, gain_target_);
                blend(mix_, mix_target_);
                for (size_t j = 0; j < current_.size(); ++j) {
                    blend(current_[j].b0, target_[j].b0);
                    blend(current_[j].b1, target_[j].b1);
                    blend(current_[j].b2, target_[j].b2);
                    blend(current_[j].a1, target_[j].a1);
                    blend(current_[j].a2, target_[j].a2);
                }
                if (!--remaining_) {
                    current_ = target_;
                    gain_ = gain_target_;
                    mix_ = mix_target_;
                    if (!mix_) {
                        state_ = {};
                        return;
                    }
                }
            }
            for (unsigned ch = 0; ch < channels; ++ch) {
                const double dry = pcm[i * channels + ch] / full_scale;
                double x = dry * gain_;
                for (size_t j = 0; j < current_.size(); ++j) {
                    const auto &p = current_[j];
                    auto &d = state_[ch][j];
                    const double y = p.b0 * x + d[0];
                    d[0] = p.b1 * x - p.a1 * y + d[1];
                    d[1] = p.b2 * x - p.a2 * y;
                    x = y;
                }
                const auto sample = dry + mix_ * (x - dry);
                if (sample < -1. || sample > 1.) ++clipped_samples_;
                pcm[i * channels + ch] = static_cast<Sample>(
                    std::lround(std::clamp(sample, -1., 1.) * full_scale));
            }
        }
    }

private:
    Settings config_{};
    uint64_t clipped_samples_ = 0;
    unsigned rate_ = 0, remaining_ = 0;
    std::array<Peak, 10> current_{}, target_{};
    std::array<std::array<std::array<double, 2>, 10>, 2> state_{};
    double gain_ = 1., gain_target_ = 1., mix_ = 0., mix_target_ = 0.;
};
} // namespace pcm_eq
