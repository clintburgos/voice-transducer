// Sanitizes non-finite inputs, removes DC offset, applies a C1-continuous soft limiter into [-1.0, 1.0], and tracks peak/NaN diagnostics.

#include "dsp/safety_mixer.hpp"

#include <algorithm>
#include <cmath>

namespace vt {

namespace {

inline constexpr float kDcPole = 0.9993f;
inline constexpr float kSoftKnee = 0.85f;
inline constexpr float kHeadroom = 0.15f;

inline float soft_limit_c1(float x) noexcept {
    const float ax = std::abs(x);
    if (ax <= kSoftKnee) {
        return x;
    }
    const float shaped = kSoftKnee + kHeadroom * std::tanh((ax - kSoftKnee) / kHeadroom);
    return std::copysign(shaped, x);
}

}  // namespace

void SafetyMixer::reset() noexcept {
    dc_l_ = ChannelDcState{};
    dc_r_ = ChannelDcState{};
    metrics_ = SafetyMetrics{};
    last_gr_db_ = 0.0f;
}

void SafetyMixer::reset_metrics() noexcept {
    metrics_ = SafetyMetrics{};
    last_gr_db_ = 0.0f;
}

void SafetyMixer::set_output_trim(float trim_lin) noexcept {
    output_trim_ = std::isfinite(trim_lin) ? clampf(trim_lin, 0.01f, 16.0f) : 1.0f;
}

float SafetyMixer::process_channel(float x, ChannelDcState& state) noexcept {
    // Causal 1st-order DC blocker with finite and denormal guards.
    float y = x - state.x_prev + kDcPole * state.y_prev;
    if (!std::isfinite(y)) {
        ++metrics_.non_finite_count;
        state.x_prev = 0.0f;
        state.y_prev = 0.0f;
        return 0.0f;
    }
    flush_denormal(y);
    state.x_prev = x;
    state.y_prev = y;
    flush_denormal(state.x_prev);
    flush_denormal(state.y_prev);

    const float ay = std::abs(y);
    float limited = soft_limit_c1(y);
    if (!std::isfinite(limited)) {
        ++metrics_.non_finite_count;
        limited = 0.0f;
    }
    if (ay > kSoftKnee) {
        ++metrics_.clipped_count;
        const float gr = lin_to_db(std::max(std::abs(limited), 1e-6f) / std::max(ay, 1e-6f));
        last_gr_db_ = std::min(last_gr_db_, gr);
        metrics_.max_gr_db = std::min(metrics_.max_gr_db, gr);
    }
    const float clamped = std::clamp(limited, -1.0f, 1.0f);
    metrics_.peak_abs = std::max(metrics_.peak_abs, std::abs(clamped));
    return clamped;
}

StereoSample SafetyMixer::process_sample(StereoSample perc,
                                         StereoSample tonal,
                                         float dry,
                                         float dry_mix) noexcept {
    perc.l = sanitize_finite(perc.l, metrics_.non_finite_count);
    perc.r = sanitize_finite(perc.r, metrics_.non_finite_count);
    tonal.l = sanitize_finite(tonal.l, metrics_.non_finite_count);
    tonal.r = sanitize_finite(tonal.r, metrics_.non_finite_count);
    dry = sanitize_finite(dry, metrics_.non_finite_count);
    dry_mix = clampf(sanitize_finite(dry_mix, metrics_.non_finite_count), 0.0f, 1.0f);

    last_gr_db_ = 0.0f;
    const float dry_term = dry * dry_mix;
    const float sum_l = sanitize_finite((perc.l + tonal.l + dry_term) * output_trim_, metrics_.non_finite_count);
    const float sum_r = sanitize_finite((perc.r + tonal.r + dry_term) * output_trim_, metrics_.non_finite_count);

    return StereoSample{
        process_channel(sum_l, dc_l_),
        process_channel(sum_r, dc_r_)
    };
}

}  // namespace vt
