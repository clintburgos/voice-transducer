// Estimates causal fundamental frequency (>=80 Hz), RMS envelope, breathiness, and F1/F2 vowel formants within <20 ms via octave-safe CMNDF and subband centroids.

#include "dsp/tonal_tracker.hpp"

#include <algorithm>
#include <cmath>

namespace vt {

namespace {

constexpr std::array<float, 3> kF1Centers = {320.0f, 520.0f, 760.0f};
constexpr std::array<float, 4> kF2Centers = {900.0f, 1450.0f, 2150.0f, 2750.0f};
const std::array<float, 3> kLogF1Centers = {std::log(320.0f), std::log(520.0f), std::log(760.0f)};
const std::array<float, 4> kLogF2Centers = {std::log(900.0f), std::log(1450.0f), std::log(2150.0f), std::log(2750.0f)};

inline float calc_ema_alpha(float tau_sec, float fs) noexcept {
    return 1.0f - std::exp(-1.0f / std::max(1.0f, tau_sec * fs));
}

inline void design_lpf(float fc, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 10.0f, 0.45f * fs);
    const float w0 = kTwoPi * clamped_fc / fs;
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) * 0.7071067811865475f;
    const float a0_inv = 1.0f / (1.0f + alpha);
    b0 = ((1.0f - cos_w0) * 0.5f) * a0_inv;
    b1 = (1.0f - cos_w0) * a0_inv;
    b2 = b0;
    a1 = (-2.0f * cos_w0) * a0_inv;
    a2 = (1.0f - alpha) * a0_inv;
}

inline void design_hpf(float fc, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 10.0f, 0.45f * fs);
    const float w0 = kTwoPi * clamped_fc / fs;
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) * 0.7071067811865475f;
    const float a0_inv = 1.0f / (1.0f + alpha);
    b0 = ((1.0f + cos_w0) * 0.5f) * a0_inv;
    b1 = (-(1.0f + cos_w0)) * a0_inv;
    b2 = b0;
    a1 = (-2.0f * cos_w0) * a0_inv;
    a2 = (1.0f - alpha) * a0_inv;
}

inline void design_bpf_q(float fc, float q, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 20.0f, 0.45f * fs);
    const float w0 = kTwoPi * clamped_fc / fs;
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) / (2.0f * std::max(0.5f, q));
    const float a0_inv = 1.0f / (1.0f + alpha);
    b0 = alpha * a0_inv;
    b1 = 0.0f;
    b2 = -alpha * a0_inv;
    a1 = (-2.0f * cos_w0) * a0_inv;
    a2 = (1.0f - alpha) * a0_inv;
}

}  // namespace

TonalTracker::TonalTracker() noexcept {
    configure(kDefaultSampleRate);
}

void TonalTracker::configure(float sample_rate,
                             float min_f0_hz,
                             float max_f0_hz,
                             float enter_db,
                             float exit_db,
                             float wind_hpf_hz,
                             float voicing_d_prime_exit) noexcept {
    sample_rate_ = clampf(sample_rate, kMinSampleRate, kMaxSampleRate);
    wind_hpf_hz_ = std::isfinite(wind_hpf_hz) ? clampf(wind_hpf_hz, 5.0f, 300.0f) : 5.0f;
    set_voicing_d_prime_exit(voicing_d_prime_exit);

    // 1st-order DC/wind HPF.
    const float k = std::tan(kPi * wind_hpf_hz_ / sample_rate_);
    const float denom = 1.0f + k;
    dc_b0_ = 1.0f / denom;
    dc_b1_ = -dc_b0_;
    dc_a1_ = (k - 1.0f) / denom;

    // High-band energy HPF (> 2500 Hz) for breathiness.
    design_hpf(2500.0f, sample_rate_, breath_hpf_.b0, breath_hpf_.b1, breath_hpf_.b2, breath_hpf_.a1, breath_hpf_.a2);

    // 3 F1 subbands and 4 F2 subbands (650-3000 Hz, Q = 3.5 constant-0dB-peak RBJ BPF).
    for (size_t i = 0; i < 3; ++i) {
        design_bpf_q(kF1Centers[i], 3.5f, sample_rate_, f1_bands_[i].b0, f1_bands_[i].b1, f1_bands_[i].b2, f1_bands_[i].a1, f1_bands_[i].a2);
    }
    for (size_t i = 0; i < 4; ++i) {
        design_bpf_q(kF2Centers[i], 3.5f, sample_rate_, f2_bands_[i].b0, f2_bands_[i].b1, f2_bands_[i].b2, f2_bands_[i].a1, f2_bands_[i].a2);
    }

    window_size_ = std::max(16, static_cast<int>(std::lround(sample_rate_ * 0.003333f)));
    hop_size_ = std::max(1, static_cast<int>(std::lround(sample_rate_ * 0.0005f)));
    min_f0_hz_ = -1.0f;  // Force set_f0_range() to initialize bandpass & lag bounds.
    set_f0_range(min_f0_hz, max_f0_hz);
    marginal_threshold_samples_ = std::max(hop_size_, static_cast<int>(std::lround(0.002f * sample_rate_)));
    onset_snap_window_samples_ = std::max(hop_size_, static_cast<int>(std::lround(0.010f * sample_rate_)));

    alpha_rms_ = calc_ema_alpha(0.005f, sample_rate_);
    alpha_fast_ = calc_ema_alpha(0.003f, sample_rate_);
    alpha_slow_ = calc_ema_alpha(0.040f, sample_rate_);
    alpha_f0_slew_ = calc_ema_alpha(0.004f, sample_rate_);
    alpha_formant_ = calc_ema_alpha(0.010f, sample_rate_);
    alpha_formant_hop_ = 1.0f - std::pow(1.0f - alpha_formant_, static_cast<float>(hop_size_));
    alpha_accent_ = calc_ema_alpha(0.025f, sample_rate_);

    set_thresholds_db(enter_db, exit_db);
    active_rms_thresh_ = db_to_lin(-72.0f);

    reset();
}

void TonalTracker::set_thresholds_db(float enter_db, float exit_db) noexcept {
    const float ent = std::isfinite(enter_db) ? clampf(enter_db, -80.0f, -10.0f) : -50.0f;
    const float ext = std::isfinite(exit_db) ? clampf(exit_db, -85.0f, ent - 1.0f) : (ent - 4.0f);
    enter_rms_thresh_ = db_to_lin(ent);
    exit_rms_thresh_ = db_to_lin(ext);
    snap_rms_thresh_ = db_to_lin(std::min(-10.0f, ent + 5.0f));
}

void TonalTracker::set_voicing_d_prime_exit(float d_prime_exit) noexcept {
    voicing_d_prime_exit_ = std::isfinite(d_prime_exit) ? clampf(d_prime_exit, 0.20f, 0.65f) : 0.30f;
}

void TonalTracker::set_wind_hpf_hz(float wind_hpf_hz) noexcept {
    wind_hpf_hz_ = std::isfinite(wind_hpf_hz) ? clampf(wind_hpf_hz, 5.0f, 300.0f) : 5.0f;
    const float k = std::tan(kPi * wind_hpf_hz_ / sample_rate_);
    const float denom = 1.0f + k;
    dc_b0_ = 1.0f / denom;
    dc_b1_ = -dc_b0_;
    dc_a1_ = (k - 1.0f) / denom;
}

void TonalTracker::set_f0_range(float min_f0_hz, float max_f0_hz) noexcept {
    const float new_min = std::isfinite(min_f0_hz) ? clampf(min_f0_hz, 30.0f, 200.0f) : 75.0f;
    const float new_max = std::isfinite(max_f0_hz) ? clampf(max_f0_hz, std::max(200.0f, new_min + 50.0f), 2000.0f) : 800.0f;
    if (std::abs(new_min - min_f0_hz_) < 1e-4f && std::abs(new_max - max_f0_hz_) < 1e-4f) {
        return;
    }
    min_f0_hz_ = new_min;
    max_f0_hz_ = new_max;

    const float pitch_hp_fc = (min_f0_hz_ < 74.0f) ? clampf(0.75f * min_f0_hz_, 18.0f, 65.0f) : 65.0f;
    const float pitch_lp_fc = (max_f0_hz_ > 801.0f) ? clampf(max_f0_hz_ * 1.15f, 750.0f, 0.42f * sample_rate_) : 750.0f;
    const float kp = std::tan(kPi * clampf(pitch_hp_fc, 10.0f, 0.45f * sample_rate_) / sample_rate_);
    const float denom_p = 1.0f + kp;
    pitch_hpf_b0_ = 1.0f / denom_p;
    pitch_hpf_b1_ = -pitch_hpf_b0_;
    pitch_hpf_a1_ = (kp - 1.0f) / denom_p;
    design_lpf(pitch_lp_fc, sample_rate_, pitch_lpf_.b0, pitch_lpf_.b1, pitch_lpf_.b2, pitch_lpf_.a1, pitch_lpf_.a2);

    tau_min_ = std::max(2, static_cast<int>(std::floor(sample_rate_ / max_f0_hz_)));
    const int max_allowed_tau = std::min(static_cast<int>(kMaxTau), static_cast<int>(kRingCapacity) - window_size_ - 2);
    tau_max_ = static_cast<int>(clampf(static_cast<float>(std::floor(sample_rate_ / min_f0_hz_)),
                                       static_cast<float>(tau_min_ + 2),
                                       static_cast<float>(max_allowed_tau)));
    onset_snap_window_samples_ = std::max(hop_size_,
                                          static_cast<int>(std::lround((min_f0_hz_ < 75.0f ? 0.022f : 0.010f) * sample_rate_)));
}

void TonalTracker::reset() noexcept {
    dc_x1_ = 0.0f;
    dc_y1_ = 0.0f;
    pitch_hpf_x1_ = 0.0f;
    pitch_hpf_y1_ = 0.0f;
    preemph_x1_ = 0.0f;

    pitch_lpf_.reset_state();
    breath_hpf_.reset_state();
    for (size_t i = 0; i < 3; ++i) {
        f1_bands_[i].reset_state();
        f1_energy_[i] = 0.0f;
    }
    for (size_t i = 0; i < 4; ++i) {
        f2_bands_[i].reset_state();
        f2_energy_[i] = 0.0f;
    }

    bp_ring_.fill(0.0f);
    cmndf_.fill(1.0f);
    write_pos_ = 0;
    hop_counter_ = 0;
    formant_hop_counter_ = 0;
    marginal_samples_ = 0;
    active_samples_ = 0;
    onset_assist_samples_ = 0;
    voiced_age_samples_ = 0;

    voiced_ms_ = 0.0f;
    bp_ms_ = 0.0f;
    fast_ms_ = 0.0f;
    slow_ms_ = 0.0f;
    high_ms_ = 0.0f;
    env_ = 0.0f;
    bp_rms_ = 0.0f;
    min_env_while_unvoiced_ = 0.0f;
    guard_min_env_ = 0.0f;

    voiced_ = false;
    pending_new_onset_ = false;
    post_suppress_guard_ = false;
    d_prime_min_ = 1.0f;
    f0_target_ = 110.0f;
    f0_hz_ = 110.0f;
    noisiness_ = 0.0f;
    accent_ = 0.0f;
    f1_hz_ = 500.0f;
    f2_hz_ = 1500.0f;
}

void TonalTracker::run_cmndf_hop() noexcept {
    // Only evaluate up to lags where signal energy exists (Wait at least tau_min + window_size).
    if (active_samples_ < tau_min_ + window_size_) {
        d_prime_min_ = 1.0f;
        marginal_samples_ = 0;
        if (voiced_) {
            voiced_ = false;
            min_env_while_unvoiced_ = env_;
        }
        return;
    }

    const int eff_tau_max = std::min(tau_max_, std::max(tau_min_ + 1, active_samples_ - window_size_));
    const float* cur = &bp_ring_[write_pos_ + kRingCapacity - static_cast<size_t>(window_size_)];

    float e0_0 = 0.0f, e0_1 = 0.0f, e0_2 = 0.0f, e0_3 = 0.0f;
    int j0 = 0;
    for (; j0 + 3 < window_size_; j0 += 4) {
        const float v0 = cur[j0];
        const float v1 = cur[j0 + 1];
        const float v2 = cur[j0 + 2];
        const float v3 = cur[j0 + 3];
        e0_0 += v0 * v0;
        e0_1 += v1 * v1;
        e0_2 += v2 * v2;
        e0_3 += v3 * v3;
    }
    float e0 = (e0_0 + e0_1) + (e0_2 + e0_3);
    for (; j0 < window_size_; ++j0) {
        e0 += cur[j0] * cur[j0];
    }

    const bool onset_ramp_assist = (onset_assist_samples_ < tau_max_ + 2 * window_size_);
    float e_tau = e0;
    float running_sum = 0.0f;
    cmndf_[0] = 1.0f;
    for (int tau = 1; tau <= eff_tau_max; ++tau) {
        const float* lagged = cur - tau;
        const float enter_s = lagged[0];
        const float exit_s = lagged[window_size_];
        e_tau = std::max(0.0f, e_tau + enter_s * enter_s - exit_s * exit_s);

        float r0 = 0.0f, r1 = 0.0f, r2 = 0.0f, r3 = 0.0f;
        float r4 = 0.0f, r5 = 0.0f, r6 = 0.0f, r7 = 0.0f;
        int j = 0;
        for (; j + 7 < window_size_; j += 8) {
            r0 += cur[j] * lagged[j];
            r1 += cur[j + 1] * lagged[j + 1];
            r2 += cur[j + 2] * lagged[j + 2];
            r3 += cur[j + 3] * lagged[j + 3];
            r4 += cur[j + 4] * lagged[j + 4];
            r5 += cur[j + 5] * lagged[j + 5];
            r6 += cur[j + 6] * lagged[j + 6];
            r7 += cur[j + 7] * lagged[j + 7];
        }
        float r = ((r0 + r1) + (r2 + r3)) + ((r4 + r5) + (r6 + r7));
        for (; j < window_size_; ++j) {
            r += cur[j] * lagged[j];
        }

        float d_val = 0.0f;
        if (onset_ramp_assist && e0 > 1e-12f && e_tau >= 0.15f * e0 && e_tau < 0.75f * e0) {
            const float norm = std::sqrt(e0 * e_tau);
            const float cos_sim = clampf(r / std::max(norm, 1e-12f), -1.0f, 1.0f);
            d_val = (e0 + e_tau) * (1.0f - cos_sim);
        } else {
            d_val = std::max(0.0f, e0 + e_tau - 2.0f * r);
        }
        running_sum += d_val;
        cmndf_[static_cast<size_t>(tau)] =
            (running_sum > 1e-12f) ? (d_val * static_cast<float>(tau) / running_sum) : 1.0f;
    }

    // 1. Find first dip below 0.18f, or global minimum if none < 0.18f.
    int best_tau = tau_min_;
    float best_val = cmndf_[static_cast<size_t>(tau_min_)];
    bool found_dip = false;
    for (int tau = tau_min_; tau <= eff_tau_max; ++tau) {
        if (cmndf_[static_cast<size_t>(tau)] < 0.18f) {
            while (tau + 1 <= eff_tau_max && cmndf_[static_cast<size_t>(tau + 1)] < cmndf_[static_cast<size_t>(tau)]) {
                ++tau;
            }
            best_tau = tau;
            best_val = cmndf_[static_cast<size_t>(tau)];
            found_dip = true;
            break;
        }
    }
    if (!found_dip) {
        for (int tau = tau_min_ + 1; tau <= eff_tau_max; ++tau) {
            const float v = cmndf_[static_cast<size_t>(tau)];
            if (v < best_val) {
                best_val = v;
                best_tau = tau;
            }
        }
    }

    // Reject artificial boundary truncation when history has not yet reached tau_max_.
    const bool truncated_boundary = (eff_tau_max < tau_max_) && (best_tau >= eff_tau_max - 4);
    if (truncated_boundary) {
        best_val = 1.0f;
    }

    // 2. Octave/formant-safe disambiguation: scan all integer multiples k * base_tau <= eff_tau_max
    // and promote to the deepest valid multiple so strong F1 formants never override f0.
    if (!truncated_boundary) {
        const int base_tau = best_tau;
        int promoted_tau = best_tau;
        float promoted_val = best_val;
        for (int k = 2; k * base_tau <= eff_tau_max; ++k) {
            const int center = k * base_tau;
            const int lo = std::max(tau_min_, center - 2);
            const int hi = std::min(eff_tau_max, center + 2);
            int local_tau = lo;
            float local_val = cmndf_[static_cast<size_t>(lo)];
            for (int t = lo + 1; t <= hi; ++t) {
                const float v = cmndf_[static_cast<size_t>(t)];
                if (v < local_val) {
                    local_val = v;
                    local_tau = t;
                }
            }
            const float max_promote = std::min(0.24f, best_val + 0.08f);
            const bool significantly_deeper = (best_val > 0.010f) && (local_val < 0.72f * best_val);
            if (local_val < max_promote && significantly_deeper && local_val < promoted_val) {
                promoted_tau = local_tau;
                promoted_val = local_val;
            }
        }
        best_tau = promoted_tau;
        best_val = promoted_val;

        // If the first dip was only a shallow formant/subharmonic side-lobe (> 0.015f),
        // check for a much deeper fundamental dip further out in [best_tau + 1, eff_tau_max].
        if (best_val > 0.015f) {
            int g_tau = best_tau;
            float g_val = best_val;
            for (int t = best_tau + 1; t <= eff_tau_max; ++t) {
                const float v = cmndf_[static_cast<size_t>(t)];
                if (v < g_val) {
                    g_val = v;
                    g_tau = t;
                }
            }
            if (g_tau > best_tau && g_val < 0.45f * best_val && g_val < 0.12f) {
                best_tau = g_tau;
                best_val = g_val;
            }
        }
    }

    d_prime_min_ = best_val;

    // 3. Parabolic interpolation around best_tau, clamped to [tau_min, eff_tau_max].
    float tau_interp = static_cast<float>(best_tau);
    if (best_tau > tau_min_ && best_tau < eff_tau_max) {
        const float s0 = cmndf_[static_cast<size_t>(best_tau - 1)];
        const float s1 = cmndf_[static_cast<size_t>(best_tau)];
        const float s2 = cmndf_[static_cast<size_t>(best_tau + 1)];
        const float denom = 2.0f * (s0 - 2.0f * s1 + s2);
        if (std::abs(denom) > 1e-12f) {
            const float delta = clampf((s0 - s2) / denom, -0.5f, 0.5f);
            tau_interp = clampf(tau_interp + delta, static_cast<float>(tau_min_), static_cast<float>(eff_tau_max));
        }
    }

    const float f0_lo = std::min(65.0f, min_f0_hz_ * 0.90f);
    const float f0_hi = std::max(1200.0f, max_f0_hz_ * 1.15f);
    const float f0_est = clampf(sample_rate_ / std::max(1.0f, tau_interp), f0_lo, f0_hi);

    // 4. Schmitt-trigger voicing hysteresis with in-band pitch energy & post-suppression tail guard.
    const bool in_band_enter = (env_ > enter_rms_thresh_) && (bp_rms_ > 0.20f * env_);
    const bool in_band_exit = (env_ < exit_rms_thresh_) || (bp_rms_ < 0.12f * env_);
    const bool full_window_ready = (active_samples_ >= tau_max_ + window_size_);
    const float d_scale = clampf(voicing_d_prime_exit_ / 0.30f, 1.0f, 1.85f);
    const float full_enter_thresh = clampf(0.14f * d_scale, 0.14f, 0.28f);
    const float full_marginal_thresh = clampf(0.20f * d_scale, 0.20f, 0.36f);
    const int low_f0_tau_floor = static_cast<int>(sample_rate_ / 160.0f);
    const bool sub75_tentative_ready = (min_f0_hz_ < 75.0f) &&
                                       (active_samples_ >= static_cast<int>(sample_rate_ / 75.0f) + window_size_) &&
                                       !truncated_boundary &&
                                       (best_tau >= low_f0_tau_floor) &&
                                       (best_tau < eff_tau_max - 8);
    const bool was_voiced = voiced_;
    if (!voiced_) {
        if (!post_suppress_guard_ && in_band_enter) {
            // Before full fundamental history is available, require very clean periodicity (< 0.035f)
            // for higher dips so F1 formants cannot false-lock, while allowing earlier tentative lock
            // once a genuine sub-75 Hz cycle completes. Entry scales proportionally with voicing_d_prime_exit_.
            float enter_thresh = 0.035f;
            if (full_window_ready) {
                enter_thresh = full_enter_thresh;
            } else if (sub75_tentative_ready) {
                enter_thresh = std::min(0.16f, 0.08f * d_scale);
            }
            if (d_prime_min_ < enter_thresh) {
                voiced_ = true;
                marginal_samples_ = 0;
            } else if (full_window_ready && d_prime_min_ < full_marginal_thresh) {
                marginal_samples_ += hop_size_;
                if (marginal_samples_ >= marginal_threshold_samples_) {
                    voiced_ = true;
                    marginal_samples_ = 0;
                }
            } else {
                marginal_samples_ = 0;
            }
        } else {
            marginal_samples_ = 0;
        }
    } else {
        if (d_prime_min_ > voicing_d_prime_exit_ || in_band_exit) {
            voiced_ = false;
            marginal_samples_ = 0;
            voiced_age_samples_ = 0;
            min_env_while_unvoiced_ = env_;
        }
    }

    if (voiced_) {
        f0_target_ = f0_est;
        if (!was_voiced) {
            pending_new_onset_ = true;
            voiced_age_samples_ = 0;
            if (min_env_while_unvoiced_ < snap_rms_thresh_) {
                f0_hz_ = f0_target_;
            }
        } else {
            voiced_age_samples_ += hop_size_;
            // Within the first 10 ms after an onset from silence, snap cleanly as f0_target_ settles
            // across the first full fundamental period (e.g. 44.1 kHz 80/110 Hz ramped onset).
            if (voiced_age_samples_ <= onset_snap_window_samples_ &&
                min_env_while_unvoiced_ < snap_rms_thresh_ &&
                d_prime_min_ < 0.08f) {
                f0_hz_ = f0_target_;
            }
        }
    }
}

TonalFeatures TonalTracker::process_sample(float x, bool suppress_tonal) noexcept {
    if (!std::isfinite(x)) {
        x = 0.0f;
    }

    // 1. Causal 5 Hz DC HPF.
    float x_hp = dc_b0_ * x + dc_b1_ * dc_x1_ - dc_a1_ * dc_y1_;
    flush_denormal(x_hp);
    dc_x1_ = x;
    dc_y1_ = x_hp;
    flush_denormal(dc_x1_);
    flush_denormal(dc_y1_);

    // 2. Envelopes & breathiness high-band energy.
    const float x2 = x_hp * x_hp;
    voiced_ms_ += alpha_rms_ * (x2 - voiced_ms_);
    fast_ms_ += alpha_fast_ * (x2 - fast_ms_);
    slow_ms_ += alpha_slow_ * (x2 - slow_ms_);
    flush_denormal(voiced_ms_);
    flush_denormal(fast_ms_);
    flush_denormal(slow_ms_);
    env_ = std::sqrt(std::max(0.0f, voiced_ms_));

    const float y_high = breath_hpf_.process(x_hp);
    high_ms_ += alpha_rms_ * (y_high * y_high - high_ms_);
    flush_denormal(high_ms_);

    if (!voiced_) {
        min_env_while_unvoiced_ = std::min(min_env_while_unvoiced_, env_);
        if (env_ <= snap_rms_thresh_) {
            onset_assist_samples_ = 0;
        } else if (onset_assist_samples_ < static_cast<int>(kRingCapacity)) {
            ++onset_assist_samples_;
        }
    } else if (onset_assist_samples_ < static_cast<int>(kRingCapacity)) {
        ++onset_assist_samples_;
    }

    if (env_ >= active_rms_thresh_) {
        if (active_samples_ < static_cast<int>(kRingCapacity)) {
            ++active_samples_;
        }
    } else {
        active_samples_ = 0;
    }

    // 3. Causal bandpass (1st-order 65 Hz HPF + 2nd-order 750 Hz LPF) into mirrored ring buffer.
    float bp_hp = pitch_hpf_b0_ * x_hp + pitch_hpf_b1_ * pitch_hpf_x1_ - pitch_hpf_a1_ * pitch_hpf_y1_;
    flush_denormal(bp_hp);
    pitch_hpf_x1_ = x_hp;
    pitch_hpf_y1_ = bp_hp;
    flush_denormal(pitch_hpf_x1_);
    flush_denormal(pitch_hpf_y1_);
    const float bp = pitch_lpf_.process(bp_hp);
    bp_ms_ += alpha_rms_ * (bp * bp - bp_ms_);
    flush_denormal(bp_ms_);
    bp_rms_ = std::sqrt(std::max(0.0f, bp_ms_));
    bp_ring_[write_pos_] = bp;
    bp_ring_[write_pos_ + kRingCapacity] = bp;
    write_pos_ = (write_pos_ + 1) & kRingMask;

    // 4. Causal Formant Tracking (F1, F2): pre-emphasis -> 3+3 biquad subbands -> log centroids.
    const float x_pe = x_hp - 0.7f * preemph_x1_;
    preemph_x1_ = x_hp;
    flush_denormal(preemph_x1_);

    for (size_t i = 0; i < 3; ++i) {
        const float y1 = f1_bands_[i].process(x_pe);
        f1_energy_[i] += alpha_formant_ * (y1 * y1 - f1_energy_[i]);
        flush_denormal(f1_energy_[i]);
    }
    for (size_t i = 0; i < 4; ++i) {
        const float y2 = f2_bands_[i].process(x_pe);
        f2_energy_[i] += alpha_formant_ * (y2 * y2 - f2_energy_[i]);
        flush_denormal(f2_energy_[i]);
    }
    ++formant_hop_counter_;
    if (formant_hop_counter_ >= hop_size_) {
        formant_hop_counter_ = 0;
        float sum_e1 = 0.0f;
        float sum_e2 = 0.0f;
        float log_sum_1 = 0.0f;
        float log_sum_2 = 0.0f;
        for (size_t i = 0; i < 3; ++i) {
            sum_e1 += f1_energy_[i];
            log_sum_1 += f1_energy_[i] * kLogF1Centers[i];
        }
        for (size_t i = 0; i < 4; ++i) {
            sum_e2 += f2_energy_[i];
            log_sum_2 += f2_energy_[i] * kLogF2Centers[i];
        }
        if (sum_e1 > 1e-9f) {
            const float f1_raw = clampf(std::exp(log_sum_1 / sum_e1), 260.0f, 850.0f);
            f1_hz_ += alpha_formant_hop_ * (f1_raw - f1_hz_);
            flush_denormal(f1_hz_);
        }
        if (sum_e2 > 1e-9f) {
            const float f2_raw = clampf(std::exp(log_sum_2 / sum_e2), 650.0f, 3000.0f);
            f2_hz_ += alpha_formant_hop_ * (f2_raw - f2_hz_);
            flush_denormal(f2_hz_);
        }
    }

    const float fast_rms = std::sqrt(std::max(0.0f, fast_ms_));
    const float slow_rms = std::sqrt(std::max(0.0f, slow_ms_));

    // 5. Suppression handling & hop-rate CMNDF pitch tracking.
    pending_new_onset_ = false;
    if (suppress_tonal) {
        if (voiced_) {
            voiced_ = false;
            min_env_while_unvoiced_ = env_;
        }
        if (!post_suppress_guard_) {
            guard_min_env_ = env_;
        } else {
            guard_min_env_ = std::min(guard_min_env_, env_);
        }
        post_suppress_guard_ = true;
        marginal_samples_ = 0;
        hop_counter_ = 0;
        d_prime_min_ = 1.0f;
    } else {
        if (post_suppress_guard_) {
            guard_min_env_ = std::min(guard_min_env_, env_);
            if (env_ < exit_rms_thresh_ ||
                fast_rms >= 0.90f * slow_rms ||
                (env_ > enter_rms_thresh_ && env_ > 1.8f * guard_min_env_)) {
                post_suppress_guard_ = false;
                onset_assist_samples_ = 0;
                min_env_while_unvoiced_ = std::min(min_env_while_unvoiced_, guard_min_env_);
            }
        }
        ++hop_counter_;
        if (hop_counter_ >= hop_size_) {
            hop_counter_ = 0;
            run_cmndf_hop();
        }
    }

    if (voiced_) {
        f0_hz_ += alpha_f0_slew_ * (f0_target_ - f0_hz_);
        flush_denormal(f0_hz_);
    }

    // 6. Breathiness (noisiness) and onset accent.
    const float d_term = clampf((d_prime_min_ - 0.04f) / 0.35f, 0.0f, 1.0f);
    const float high_ratio = clampf(high_ms_ / (voiced_ms_ + 1e-12f), 0.0f, 1.0f);
    noisiness_ = clampf(0.6f * d_term + 0.4f * high_ratio, 0.0f, 1.0f);

    const float raw_accent = voiced_ ? clampf((fast_rms - slow_rms) / (slow_rms + 0.02f), 0.0f, 1.0f) : 0.0f;
    if (pending_new_onset_) {
        accent_ = std::max(accent_, std::max(raw_accent, clampf(env_ * 1.5f, 0.0f, 1.0f)));
    } else {
        accent_ += alpha_accent_ * (raw_accent - accent_);
        flush_denormal(accent_);
    }

    TonalFeatures out{};
    out.voiced = voiced_;
    out.new_onset = pending_new_onset_;
    const float out_f0_lo = std::min(65.0f, min_f0_hz_ * 0.90f);
    const float out_f0_hi = std::max(1200.0f, max_f0_hz_ * 1.15f);
    out.f0_hz = clampf(f0_hz_, out_f0_lo, out_f0_hi);
    out.env = env_;
    out.noisiness = noisiness_;
    out.accent = clampf(accent_, 0.0f, 1.0f);
    out.f1_hz = clampf(f1_hz_, 260.0f, 850.0f);
    out.f2_hz = clampf(f2_hz_, 650.0f, 3000.0f);
    return out;
}

}  // namespace vt
