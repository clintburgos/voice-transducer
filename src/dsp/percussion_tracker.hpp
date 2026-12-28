#pragma once
// Detects causal plosive/fricative transient onsets, classifies kick/snare/hi-hat triggers within <15 ms, and emits dynamic tonal-suppression state.

#include "dsp/types.hpp"

namespace vt {

class PercussionTracker {
public:
    PercussionTracker() noexcept;

    void configure(float sample_rate,
                   float wind_hpf_hz = 5.0f,
                   float thresh_scale = 1.0f,
                   float kick_thresh_scale = 1.0f,
                   float snare_thresh_scale = 1.0f,
                   float hat_thresh_scale = 1.0f,
                   float cooldown_ms = 35.0f) noexcept;
    void set_thresh_scale(float thresh_scale) noexcept;
    void set_band_thresh_scales(float kick_scale, float snare_scale, float hat_scale) noexcept;
    void set_cooldown_ms(float cooldown_ms) noexcept;
    void set_wind_hpf_hz(float wind_hpf_hz) noexcept;
    void reset() noexcept;
    PercussionFeatures process_sample(float x) noexcept;

private:
    struct Biquad {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
        float x1 = 0.0f;
        float x2 = 0.0f;
        float y1 = 0.0f;
        float y2 = 0.0f;

        void reset_state() noexcept {
            x1 = 0.0f;
            x2 = 0.0f;
            y1 = 0.0f;
            y2 = 0.0f;
        }

        float process(float x) noexcept {
            float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
            flush_denormal(y);
            x2 = x1;
            x1 = x;
            y2 = y1;
            y1 = y;
            flush_denormal(x1);
            flush_denormal(x2);
            flush_denormal(y1);
            flush_denormal(y2);
            return y;
        }
    };

    float sample_rate_ = kDefaultSampleRate;
    float wind_hpf_hz_ = 5.0f;
    float thresh_scale_ = 1.0f;
    float kick_thresh_scale_ = 1.0f;
    float snare_thresh_scale_ = 1.0f;
    float hat_thresh_scale_ = 1.0f;
    float cooldown_ms_ = 35.0f;

    // 1st-order 5 Hz causal DC high-pass filter.
    float dc_b0_ = 1.0f;
    float dc_b1_ = -1.0f;
    float dc_a1_ = 0.0f;
    float dc_x1_ = 0.0f;
    float dc_y1_ = 0.0f;
    float prev_xhp_ = 0.0f;

    // Filter bank.
    Biquad low_band_{};
    Biquad mid_band_{};
    Biquad high_band_{};

    // Envelope / feature time constants.
    float alpha_fast_ = 0.0f;
    float alpha_decay_ = 0.0f;
    float alpha_mid_ = 0.0f;
    float alpha_slow_up_ = 0.0f;
    float alpha_slow_down_ = 0.0f;
    float alpha_zcr_ = 0.0f;
    float alpha_suppress_rms_ = 0.0f;
    float peak_decay_ = 0.0f;
    float suppress_decay_ = 0.0f;

    // Envelope / feature states.
    float fast_ms_ = 0.0f;
    float decay_ms_ = 0.0f;
    float mid_ms_ = 0.0f;
    float slow_ms_ = 0.0f;
    float suppress_ms_ = 0.0f;
    float e_low_ = 0.0f;
    float e_low_decay_ = 0.0f;
    float e_low_mid_ = 0.0f;
    float e_low_slow_ = 0.0f;
    float e_mid_ = 0.0f;
    float e_high_ = 0.0f;
    float e_high_decay_ = 0.0f;
    float e_high_mid_ = 0.0f;
    float e_high_slow_ = 0.0f;
    float e_mh_ = 0.0f;
    float e_mh_decay_ = 0.0f;
    float e_mh_mid_ = 0.0f;
    float e_mh_slow_ = 0.0f;
    float zcr_ema_ = 0.0f;
    float peak_abs_ = 0.0f;

    // Onset discrimination state machine.
    int cooldown_samples_ = 0;
    int cooldown_total_samples_ = 0;
    int burst_window_samples_ = 0;
    int disc_window_samples_ = 0;
    int min_suppress_samples_ = 0;
    int max_suppress_samples_ = 0;

    bool armed_ = true;
    bool cand_active_ = false;
    bool cand_mh_only_ = false;
    int cand_age_ = 0;
    float pk_early_ = 0.0f;
    float pk_late_ = 0.0f;
    float rf_2ms_ = 0.0f;
    float max_mh_2ms_ = 0.0f;
    float max_crest_2ms_ = 0.0f;
    float max_zcr_2ms_ = 0.0f;
    float max_fast_mid_ratio_ = 0.0f;

    // Tonal suppression state.
    int suppress_age_ = 0;
    bool suppressing_ = false;
    float trigger_peak_rms_ = 0.0f;
    float decay_envelope_ = 0.0f;
};

}  // namespace vt
