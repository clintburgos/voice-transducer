// Detects causal plosive/fricative transient onsets, classifies kick/snare/hi-hat triggers within <15 ms, and emits dynamic tonal-suppression state.

#include "dsp/percussion_tracker.hpp"

#include <algorithm>
#include <cmath>

namespace vt {

namespace {

inline float calc_ema_alpha(float tau_sec, float fs) noexcept {
    return 1.0f - std::exp(-1.0f / std::max(1.0f, tau_sec * fs));
}

inline void design_lpf(float fc, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 5.0f, 0.45f * fs);
    const float w0 = kTwoPi * clamped_fc / fs;
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) * 0.7071067811865475f;  // Q = 1 / sqrt(2)
    const float a0_inv = 1.0f / (1.0f + alpha);
    b0 = ((1.0f - cos_w0) * 0.5f) * a0_inv;
    b1 = (1.0f - cos_w0) * a0_inv;
    b2 = b0;
    a1 = (-2.0f * cos_w0) * a0_inv;
    a2 = (1.0f - alpha) * a0_inv;
}

inline void design_hpf(float fc, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 5.0f, 0.45f * fs);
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

inline void design_bpf(float f_lo, float f_hi, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float lo = clampf(f_lo, 5.0f, 0.42f * fs);
    const float hi = clampf(f_hi, lo + 20.0f, 0.45f * fs);
    const float fc = std::sqrt(lo * hi);
    const float q = fc / std::max(1.0f, hi - lo);
    const float w0 = kTwoPi * fc / fs;
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) / (2.0f * q);
    const float a0_inv = 1.0f / (1.0f + alpha);
    b0 = alpha * a0_inv;
    b1 = 0.0f;
    b2 = -alpha * a0_inv;
    a1 = (-2.0f * cos_w0) * a0_inv;
    a2 = (1.0f - alpha) * a0_inv;
}

}  // namespace

PercussionTracker::PercussionTracker() noexcept {
    configure(kDefaultSampleRate);
}

void PercussionTracker::configure(float sample_rate,
                                  float wind_hpf_hz,
                                  float thresh_scale,
                                  float kick_thresh_scale,
                                  float snare_thresh_scale,
                                  float hat_thresh_scale,
                                  float cooldown_ms) noexcept {
    sample_rate_ = clampf(sample_rate, kMinSampleRate, kMaxSampleRate);
    wind_hpf_hz_ = std::isfinite(wind_hpf_hz) ? clampf(wind_hpf_hz, 5.0f, 300.0f) : 5.0f;
    set_thresh_scale(thresh_scale);
    set_band_thresh_scales(kick_thresh_scale, snare_thresh_scale, hat_thresh_scale);
    set_cooldown_ms(cooldown_ms);

    // Causal 1st-order DC/wind HPF via bilinear transform.
    const float k = std::tan(kPi * wind_hpf_hz_ / sample_rate_);
    const float denom = 1.0f + k;
    dc_b0_ = 1.0f / denom;
    dc_b1_ = -dc_b0_;
    dc_a1_ = (k - 1.0f) / denom;

    design_lpf(180.0f, sample_rate_, low_band_.b0, low_band_.b1, low_band_.b2, low_band_.a1, low_band_.a2);
    design_bpf(250.0f, 2000.0f, sample_rate_, mid_band_.b0, mid_band_.b1, mid_band_.b2, mid_band_.a1, mid_band_.a2);
    design_hpf(3500.0f, sample_rate_, high_band_.b0, high_band_.b1, high_band_.b2, high_band_.a1, high_band_.a2);

    alpha_fast_ = calc_ema_alpha(0.0015f, sample_rate_);
    alpha_decay_ = calc_ema_alpha(0.0030f, sample_rate_);
    alpha_mid_ = calc_ema_alpha(0.012f, sample_rate_);
    alpha_slow_up_ = calc_ema_alpha(0.045f, sample_rate_);
    alpha_slow_down_ = calc_ema_alpha(0.005f, sample_rate_);
    alpha_zcr_ = calc_ema_alpha(0.004f, sample_rate_);
    alpha_suppress_rms_ = calc_ema_alpha(0.006f, sample_rate_);
    peak_decay_ = std::exp(-1.0f / std::max(1.0f, 0.003f * sample_rate_));
    suppress_decay_ = std::exp(-1.0f / std::max(1.0f, 0.085f * sample_rate_));

    cooldown_total_samples_ = std::max(1, static_cast<int>(std::lround((cooldown_ms_ * 0.001f) * sample_rate_)));
    burst_window_samples_ = std::max(1, static_cast<int>(std::lround(0.0020f * sample_rate_)));
    disc_window_samples_ = std::max(burst_window_samples_ + 1, static_cast<int>(std::lround(0.0065f * sample_rate_)));
    min_suppress_samples_ = std::max(1, static_cast<int>(std::lround(0.024f * sample_rate_)));
    max_suppress_samples_ = std::max(min_suppress_samples_, static_cast<int>(std::lround(0.090f * sample_rate_)));

    reset();
}

void PercussionTracker::set_thresh_scale(float thresh_scale) noexcept {
    thresh_scale_ = std::isfinite(thresh_scale) ? clampf(thresh_scale, 0.1f, 4.0f) : 1.0f;
}

void PercussionTracker::set_band_thresh_scales(float kick_scale, float snare_scale, float hat_scale) noexcept {
    kick_thresh_scale_ = std::isfinite(kick_scale) ? clampf(kick_scale, 0.25f, 4.0f) : 1.0f;
    snare_thresh_scale_ = std::isfinite(snare_scale) ? clampf(snare_scale, 0.25f, 4.0f) : 1.0f;
    hat_thresh_scale_ = std::isfinite(hat_scale) ? clampf(hat_scale, 0.25f, 4.0f) : 1.0f;
}

void PercussionTracker::set_cooldown_ms(float cooldown_ms) noexcept {
    cooldown_ms_ = std::isfinite(cooldown_ms) ? clampf(cooldown_ms, 15.0f, 200.0f) : 35.0f;
    cooldown_total_samples_ = std::max(1, static_cast<int>(std::lround((cooldown_ms_ * 0.001f) * sample_rate_)));
}

void PercussionTracker::set_wind_hpf_hz(float wind_hpf_hz) noexcept {
    wind_hpf_hz_ = std::isfinite(wind_hpf_hz) ? clampf(wind_hpf_hz, 5.0f, 300.0f) : 5.0f;
    const float k = std::tan(kPi * wind_hpf_hz_ / sample_rate_);
    const float denom = 1.0f + k;
    dc_b0_ = 1.0f / denom;
    dc_b1_ = -dc_b0_;
    dc_a1_ = (k - 1.0f) / denom;
}

void PercussionTracker::reset() noexcept {
    dc_x1_ = 0.0f;
    dc_y1_ = 0.0f;
    prev_xhp_ = 0.0f;
    low_band_.reset_state();
    mid_band_.reset_state();
    high_band_.reset_state();

    fast_ms_ = 0.0f;
    decay_ms_ = 0.0f;
    mid_ms_ = 0.0f;
    slow_ms_ = 0.0f;
    suppress_ms_ = 0.0f;
    e_low_ = 0.0f;
    e_low_decay_ = 0.0f;
    e_low_mid_ = 0.0f;
    e_low_slow_ = 0.0f;
    e_mid_ = 0.0f;
    e_high_ = 0.0f;
    e_high_decay_ = 0.0f;
    e_high_mid_ = 0.0f;
    e_high_slow_ = 0.0f;
    e_mh_ = 0.0f;
    e_mh_decay_ = 0.0f;
    e_mh_mid_ = 0.0f;
    e_mh_slow_ = 0.0f;
    zcr_ema_ = 0.0f;
    peak_abs_ = 0.0f;

    cooldown_samples_ = 0;
    armed_ = true;
    cand_active_ = false;
    cand_mh_only_ = false;
    cand_age_ = 0;
    pk_early_ = 0.0f;
    pk_late_ = 0.0f;
    rf_2ms_ = 0.0f;
    max_mh_2ms_ = 0.0f;
    max_crest_2ms_ = 0.0f;
    max_zcr_2ms_ = 0.0f;
    max_fast_mid_ratio_ = 0.0f;

    suppress_age_ = 0;
    suppressing_ = false;
    trigger_peak_rms_ = 0.0f;
    decay_envelope_ = 0.0f;
}

PercussionFeatures PercussionTracker::process_sample(float x) noexcept {
    if (!std::isfinite(x)) {
        x = 0.0f;
    }

    // 1. Causal 5 Hz DC HPF input conditioning.
    float x_hp = dc_b0_ * x + dc_b1_ * dc_x1_ - dc_a1_ * dc_y1_;
    flush_denormal(x_hp);
    dc_x1_ = x;
    dc_y1_ = x_hp;
    flush_denormal(dc_x1_);
    flush_denormal(dc_y1_);

    // 2. Causal RMS envelopes, 3-band biquads, leaky ZCR, and crest peak tracker.
    // Slow envelopes rise from mid (avoiding peak chase) and decay toward 3 ms envelope (clearing short gaps).
    const float x2 = x_hp * x_hp;
    fast_ms_ += alpha_fast_ * (x2 - fast_ms_);
    decay_ms_ += alpha_decay_ * (x2 - decay_ms_);
    mid_ms_ += alpha_mid_ * (x2 - mid_ms_);
    if (mid_ms_ > slow_ms_) {
        slow_ms_ += alpha_slow_up_ * (mid_ms_ - slow_ms_);
    } else if (decay_ms_ < slow_ms_) {
        slow_ms_ += alpha_slow_down_ * (decay_ms_ - slow_ms_);
    }
    suppress_ms_ += alpha_suppress_rms_ * (x2 - suppress_ms_);
    flush_denormal(fast_ms_);
    flush_denormal(decay_ms_);
    flush_denormal(mid_ms_);
    flush_denormal(slow_ms_);
    flush_denormal(suppress_ms_);

    const float y_low = low_band_.process(x_hp);
    const float y_mid = mid_band_.process(x_hp);
    const float y_high = high_band_.process(x_hp);

    const float yl2 = y_low * y_low;
    const float ym2 = y_mid * y_mid;
    const float yh2 = y_high * y_high;
    const float ymh2 = ym2 + yh2;

    e_low_ += alpha_fast_ * (yl2 - e_low_);
    e_low_decay_ += alpha_decay_ * (yl2 - e_low_decay_);
    e_low_mid_ += alpha_mid_ * (yl2 - e_low_mid_);
    if (e_low_mid_ > e_low_slow_) {
        e_low_slow_ += alpha_slow_up_ * (e_low_mid_ - e_low_slow_);
    } else if (e_low_decay_ < e_low_slow_) {
        e_low_slow_ += alpha_slow_down_ * (e_low_decay_ - e_low_slow_);
    }

    e_mid_ += alpha_fast_ * (ym2 - e_mid_);

    e_high_ += alpha_fast_ * (yh2 - e_high_);
    e_high_decay_ += alpha_decay_ * (yh2 - e_high_decay_);
    e_high_mid_ += alpha_mid_ * (yh2 - e_high_mid_);
    if (e_high_mid_ > e_high_slow_) {
        e_high_slow_ += alpha_slow_up_ * (e_high_mid_ - e_high_slow_);
    } else if (e_high_decay_ < e_high_slow_) {
        e_high_slow_ += alpha_slow_down_ * (e_high_decay_ - e_high_slow_);
    }

    e_mh_ += alpha_fast_ * (ymh2 - e_mh_);
    e_mh_decay_ += alpha_decay_ * (ymh2 - e_mh_decay_);
    e_mh_mid_ += alpha_mid_ * (ymh2 - e_mh_mid_);
    if (e_mh_mid_ > e_mh_slow_) {
        e_mh_slow_ += alpha_slow_up_ * (e_mh_mid_ - e_mh_slow_);
    } else if (e_mh_decay_ < e_mh_slow_) {
        e_mh_slow_ += alpha_slow_down_ * (e_mh_decay_ - e_mh_slow_);
    }

    flush_denormal(e_low_);
    flush_denormal(e_low_decay_);
    flush_denormal(e_low_mid_);
    flush_denormal(e_low_slow_);
    flush_denormal(e_mid_);
    flush_denormal(e_high_);
    flush_denormal(e_high_decay_);
    flush_denormal(e_high_mid_);
    flush_denormal(e_high_slow_);
    flush_denormal(e_mh_);
    flush_denormal(e_mh_decay_);
    flush_denormal(e_mh_mid_);
    flush_denormal(e_mh_slow_);

    const float zc = ((x_hp > 0.0f && prev_xhp_ <= 0.0f) || (x_hp < 0.0f && prev_xhp_ >= 0.0f)) ? 1.0f : 0.0f;
    prev_xhp_ = x_hp;
    zcr_ema_ += alpha_zcr_ * (zc - zcr_ema_);
    flush_denormal(zcr_ema_);

    const float abs_x = std::abs(x_hp);
    peak_abs_ = std::max(abs_x, peak_abs_ * peak_decay_);
    flush_denormal(peak_abs_);

    const float fast_rms = std::sqrt(std::max(0.0f, fast_ms_));
    const float mid_rms = std::sqrt(std::max(0.0f, mid_ms_));
    const float slow_rms = std::sqrt(std::max(0.0f, slow_ms_));
    const float suppress_rms = std::sqrt(std::max(0.0f, suppress_ms_));

    const float low_rms = std::sqrt(std::max(0.0f, e_low_));
    const float low_mid_rms = std::sqrt(std::max(0.0f, e_low_mid_));
    const float low_slow_rms = std::sqrt(std::max(0.0f, e_low_slow_));
    const float mh_rms = std::sqrt(std::max(0.0f, e_mh_));
    const float mh_mid_rms = std::sqrt(std::max(0.0f, e_mh_mid_));
    const float mh_slow_rms = std::sqrt(std::max(0.0f, e_mh_slow_));
    const float high_rms = std::sqrt(std::max(0.0f, e_high_));
    const float high_mid_rms = std::sqrt(std::max(0.0f, e_high_mid_));
    const float high_slow_rms = std::sqrt(std::max(0.0f, e_high_slow_));

    constexpr float kEps = 1e-12f;
    const float e_total = e_low_ + e_mid_ + e_high_ + kEps;
    const float low_ratio = e_low_ / e_total;
    const float mid_high_ratio = (e_mid_ + e_high_) / e_total;
    const float high_ratio = e_high_ / e_total;
    const float zcr_hz = 0.5f * zcr_ema_ * sample_rate_;
    const float crest = peak_abs_ / (fast_rms + 1e-9f);

    if (cooldown_samples_ > 0) {
        --cooldown_samples_;
    }

    // Re-arm once envelopes settle to slow baseline or enter a genuine silence drop.
    if ((mid_rms < 1.25f * slow_rms && fast_rms < 1.25f * slow_rms) ||
        fast_rms < 0.20f * mid_rms ||
        fast_rms < 0.002f) {
        armed_ = true;
    }

    PercussionFeatures out{};
    const float s = thresh_scale_;
    const float s_low = s * kick_thresh_scale_;
    const float s_snare = s * snare_thresh_scale_;
    const float s_hat = s * hat_thresh_scale_;
    const bool bb_rising = (fast_rms > std::max(0.004f * s, 2.6f * slow_rms)) && (fast_rms > 1.35f * mid_rms);
    const bool low_rising = (low_rms > std::max(0.004f * s_low, 2.6f * low_slow_rms)) && (low_rms > 1.35f * low_mid_rms);
    const bool mh_texture = (zcr_hz > 1000.0f) || (high_ratio > 0.08f);
    const bool mh_rising = mh_texture && (mh_rms > std::max(0.012f * s_snare, 2.8f * mh_slow_rms)) && (mh_rms > 1.35f * mh_mid_rms);
    const bool high_rising = mh_texture && (high_rms > std::max(0.012f * s_hat, 2.8f * high_slow_rms)) && (high_rms > 1.35f * high_mid_rms);
    const bool rising = bb_rising || low_rising || mh_rising || high_rising;

    const float cur_jump_ratio = std::max({
        fast_rms / (mid_rms + 1e-6f),
        low_rms / (low_mid_rms + 1e-6f),
        high_rms / (high_mid_rms + 1e-6f)
    });

    // 3. Causal rising-edge candidate and smooth vocal ramp rejection.
    if (!cand_active_ && armed_ && cooldown_samples_ == 0 && rising) {
        cand_active_ = true;
        cand_mh_only_ = !(bb_rising || low_rising);
        cand_age_ = 0;
        pk_early_ = abs_x;
        pk_late_ = 0.0f;
        rf_2ms_ = fast_rms;
        max_mh_2ms_ = mid_high_ratio;
        max_crest_2ms_ = crest;
        max_zcr_2ms_ = zcr_hz;
        max_fast_mid_ratio_ = cur_jump_ratio;
    } else if (cand_active_) {
        ++cand_age_;
        max_fast_mid_ratio_ = std::max(max_fast_mid_ratio_, cur_jump_ratio);
        if (cand_age_ <= burst_window_samples_) {
            if (bb_rising || low_rising) {
                cand_mh_only_ = false;
            }
            pk_early_ = std::max(pk_early_, abs_x);
            max_mh_2ms_ = std::max(max_mh_2ms_, mid_high_ratio);
            max_crest_2ms_ = std::max(max_crest_2ms_, crest);
            max_zcr_2ms_ = std::max(max_zcr_2ms_, zcr_hz);
            if (cand_age_ == burst_window_samples_) {
                rf_2ms_ = fast_rms;
            }
        } else {
            pk_late_ = std::max(pk_late_, abs_x);
        }

        if (cand_age_ >= disc_window_samples_) {
            const bool not_smooth_ramp = (pk_late_ <= 1.35f * pk_early_) && (fast_rms <= 1.55f * rf_2ms_);
            const bool perc_signature = (max_mh_2ms_ > 0.25f) || (max_zcr_2ms_ > 1800.0f) || (max_crest_2ms_ > 2.0f);
            const bool sustained_burst = (fast_rms >= 0.85f * mid_rms) ||
                                         (low_rms >= 0.90f * low_mid_rms) ||
                                         (high_rms >= 0.90f * high_mid_rms);
            const bool sharp_jump = (max_fast_mid_ratio_ > 1.80f);
            const bool mh_valid = !cand_mh_only_ || (zcr_hz > 1200.0f || max_zcr_2ms_ > 1200.0f || high_ratio > 0.12f);

            if (not_smooth_ramp && perc_signature && sustained_burst && sharp_jump && mh_valid) {
                DrumClass drum = DrumClass::Snare;
                if (!cand_mh_only_ && low_ratio > 0.48f && zcr_hz < 1600.0f) {
                    drum = DrumClass::Kick;
                } else if (high_ratio > 0.42f || zcr_hz > 4200.0f) {
                    drum = DrumClass::HiHat;
                }

                // A Snare must exhibit broadband/high-frequency burst or sharp impulsive crest,
                // never a low-ZCR harmonic vowel (e.g. 220 Hz with F1 in Mid band).
                const float band_ref = (drum == DrumClass::Kick) ? (0.004f * s_low)
                                     : (drum == DrumClass::HiHat) ? (0.012f * s_hat)
                                     : (0.004f * s_snare);
                const bool band_energy_ok = (fast_rms >= band_ref) ||
                                            (drum == DrumClass::Kick && low_rms >= band_ref) ||
                                            (drum == DrumClass::HiHat && high_rms >= band_ref);
                const bool snare_valid = (drum != DrumClass::Snare) ||
                                         (zcr_hz > 800.0f || max_zcr_2ms_ > 800.0f ||
                                          high_ratio > 0.04f || max_crest_2ms_ > 2.2f);
                if (snare_valid && band_energy_ok) {
                    out.triggered = true;
                    out.drum = drum;
                    const float peak_ref = std::max(fast_rms, std::max(pk_early_, pk_late_) * 0.70710678f);
                    out.velocity = clampf(peak_ref * 1.6f, 0.05f, 1.0f);
                    cooldown_samples_ = cooldown_total_samples_;

                    suppressing_ = true;
                    suppress_age_ = 0;
                    trigger_peak_rms_ = std::max(fast_rms, rf_2ms_);
                    decay_envelope_ = 1.35f * trigger_peak_rms_;
                } else {
                    armed_ = false;
                }
            } else {
                armed_ = false;
            }
            cand_active_ = false;
        }
    }

    // 4. Dynamic tonal suppression (24 ms min hold, extended up to 90 ms while decaying).
    if (suppressing_) {
        if (!out.triggered) {
            ++suppress_age_;
            decay_envelope_ *= suppress_decay_;
            flush_denormal(decay_envelope_);
        }
        if (suppress_age_ >= max_suppress_samples_) {
            suppressing_ = false;
        } else if (suppress_age_ >= min_suppress_samples_) {
            const float track_rms = std::max(fast_rms, suppress_rms);
            if (!(track_rms > 0.15f * trigger_peak_rms_ && fast_rms < decay_envelope_)) {
                suppressing_ = false;
            }
        }
    }

    out.suppress_tonal = suppressing_;
    out.noisiness = clampf(0.5f * mid_high_ratio + 0.5f * clampf((zcr_hz - 400.0f) / 6000.0f, 0.0f, 1.0f), 0.0f, 1.0f);
    out.transient = clampf((fast_rms / (slow_rms + 1e-4f) - 1.0f) * 0.25f, 0.0f, 1.0f);
    return out;
}

}  // namespace vt
