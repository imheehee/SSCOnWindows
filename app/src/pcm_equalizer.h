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
enum class Protection { Automatic,
                        Limiter,
                        Manual };
struct Settings {
    bool enabled = false;
    int preamp = 0;
    std::array<int, 10> bands{};
    Protection protection = Protection::Automatic;
    bool compensate = false;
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
using FilterBank = std::array<Peak, 10>;

inline FilterBank filter_bank(const Settings &s, unsigned rate) {
    FilterBank filters;
    for (size_t i = 0; i < filters.size(); ++i) filters[i] = peak(rate, frequencies[i], s.bands[i]);
    return filters;
}

inline double filter_response(const FilterBank &filters, unsigned rate, double hz) {
    const auto z = std::polar(1., -2 * pi * hz / rate);
    const auto z2 = z * z;
    double power = 1;
    for (const auto &p : filters) {
        if (p.b0 == 1. && !p.b1 && !p.b2 && !p.a1 && !p.a2) continue;
        power *= std::norm(p.b0 + p.b1 * z + p.b2 * z2) /
                 std::norm(1. + p.a1 * z + p.a2 * z2);
    }
    return 10 * std::log10(power);
}

struct GainPlan {
    double automatic_db = 0, compensation_db = 0, applied_db = 0;
};

inline GainPlan gain_plan(const Settings &s, unsigned rate, const FilterBank &filters) {
    if (!s.enabled) return {};
    GainPlan plan;
    plan.applied_db = s.preamp;
    if (s.protection == Protection::Manual ||
        (s.protection == Protection::Limiter && !s.compensate)) return plan;
    double peak_db = std::max(filter_response(filters, rate, 0.), filter_response(filters, rate, rate / 2.));
    constexpr int points = 240;
    const double base = std::pow(rate / 20., 1. / points);
    double energy = 0.;
    const double audible_limit = std::min(20000., rate / 2.);
    int energy_points = 0;
    for (double hz = 10.; hz <= rate / 2.; hz *= base) {
        const double db = filter_response(filters, rate, hz);
        peak_db = std::max(peak_db, db);
        if (s.compensate && hz >= 40. && hz <= audible_limit) {
            energy += std::pow(10., db / 10.);
            ++energy_points;
        }
    }
    for (auto hz : frequencies)
        if (hz < rate / 2.) peak_db = std::max(peak_db, filter_response(filters, rate, hz));
    if (energy_points)
        plan.compensation_db = std::clamp(-10. * std::log10(energy / energy_points), -3., 3.);
    plan.applied_db += plan.compensation_db;
    if (s.protection == Protection::Automatic) {
        // Round the estimated peak upward to a tenth of a dB. A preamp that
        // already accommodates it is preserved instead of subtracting twice.
        const double safe_db = -std::ceil(std::max(0., peak_db) * 10. - 1e-8) / 10.;
        plan.automatic_db = std::max(0., plan.applied_db - safe_db);
        plan.applied_db -= plan.automatic_db;
    }
    return plan;
}

inline double headroom(const Settings &s, unsigned rate) {
    return gain_plan(s, rate, filter_bank(s, rate)).applied_db;
}

inline double response(const Settings &s, unsigned rate, double hz, bool include_preamp = true) {
    if (!s.enabled) return 0.;
    const auto filters = filter_bank(s, rate);
    return filter_response(filters, rate, hz) +
           (include_preamp ? gain_plan(s, rate, filters).applied_db : 0.);
}

class Processor {
public:
    void configure(const Settings &s, unsigned rate) {
        if (rate == rate_ && s.enabled == config_.enabled && s.preamp == config_.preamp && s.bands == config_.bands &&
            s.protection == config_.protection && s.compensate == config_.compensate)
            return;
        rate_ = rate;
        config_ = s;
        target_ = s.enabled ? filter_bank(s, rate) : FilterBank{};
        gain_target_ = std::pow(10., gain_plan(s, rate, target_).applied_db / 20.);
        release_ = 1. - std::exp(-1. / (.08 * rate));
        mix_target_ = s.enabled ? 1. : 0.;
        remaining_ = std::max(1u, rate / 50);
    }

    double limiter_gain() const {
        return limiter_gain_;
    }

    uint64_t clipped_samples() const {
        return clipped_samples_;
    }

    void set_boost(int db) {
        if (db == boost_db_) return;
        boost_db_ = std::clamp(db, 0, 6);
        boost_target_ = std::pow(10., boost_db_ / 20.);
        boost_remaining_ = std::max(1u, rate_ / 50);
    }

    template <typename Sample>
    void process(Sample *pcm, unsigned frames, unsigned channels, double full_scale) {
        if ((!mix_ && !mix_target_ && !boost_db_ && !boost_remaining_ && limiter_gain_ == 1.) || channels > 2) return;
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
                        limiter_gain_ = 1.;
                        if (!boost_db_ && !boost_remaining_) return;
                    }
                }
            }
            if (boost_remaining_) {
                boost_ += (boost_target_ - boost_) / boost_remaining_;
                if (!--boost_remaining_) boost_ = boost_target_;
            }
            double output[2]{};
            double peak_sample = 0.;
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
                output[ch] = boost_ * (dry + mix_ * (x - dry));
                peak_sample = std::max(peak_sample, std::abs(output[ch]));
            }
            if (boost_ > 1. || (config_.enabled && config_.protection != Protection::Manual)) {
                const double knee = boost_ > 1. || config_.protection == Protection::Limiter ? .97 : .999;
                const double span = .9999 - knee;
                const double excess = std::max(0., peak_sample - knee);
                const double target = excess > 0. ? (knee + span * excess / (span + excess)) / peak_sample : 1.;
                limiter_gain_ = std::min(target, limiter_gain_ + (1. - limiter_gain_) * release_);
            } else if (remaining_) {
                limiter_gain_ += (1. - limiter_gain_) / (remaining_ + 1.);
            } else {
                limiter_gain_ = 1.;
            }
            for (unsigned ch = 0; ch < channels; ++ch) {
                const auto sample = output[ch] * limiter_gain_;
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
    int boost_db_ = 0;
    unsigned boost_remaining_ = 0;
    double boost_ = 1., boost_target_ = 1.;
    double limiter_gain_ = 1., release_ = 0.;
    double gain_ = 1., gain_target_ = 1., mix_ = 0., mix_target_ = 0.;
};
} // namespace pcm_eq
