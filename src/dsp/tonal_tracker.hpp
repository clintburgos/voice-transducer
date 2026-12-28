#pragma once
// Estimates causal fundamental frequency (>=80 Hz), RMS envelope, breathiness, and F1/F2 vowel formants within <20 ms via octave-safe CMNDF and subband centroids.

#include "dsp/types.hpp"

#include <array>

namespace vt {

class TonalTracker {
public:
    TonalTracker() noexcept;

    void configure(float sample_rate,
                   float min_f0_hz = 75.0f,
                   float max_f0_hz = 800.0f,
                   float enter_db = -50.0f,
                   float exit_db = -54.0f,
                   float wind_hpf_hz = 5.0f,
                   float voicing_d_prime_exit = 0.30f) noexcept;
    void set_thresholds_db(float enter_db, float exit_db) noexcept;
    void set_voicing_d_prime_exit(float d_prime_exit) noexcept;
    void set_f0_range(float min_f0_hz, float max_f0_hz) noexcept;
    void set_wind_hpf_hz(float wind_hpf_hz) noexcept;
    float last_d_prime_min() const noexcept { return d_prime_min_; }
    void reset() noexcept;
    TonalFeatures process_sample(float x, bool suppress_tonal) noexcept;

private:
    static constexpr size_t kRingCapacity = 8192;
    static constexpr size_t kRingMask = kRingCapacity - 1;
    static constexpr size_t kMaxTau = 6464;  // Covers 30 Hz up to 192 kHz (6400 samples).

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

    void run_cmndf_hop() noexcept;

    float sample_rate_ = kDefaultSampleRate;
    float min_f0_hz_ = 75.0f;
    float max_f0_hz_ = 800.0f;
    float wind_hpf_hz_ = 5.0f;
    float voicing_d_prime_exit_ = 0.30f;

    // 1st-order 5 Hz DC HPF for broadband RMS & formant pre-emphasis input.
    float dc_b0_ = 1.0f;
    float dc_b1_ = -1.0f;
    float dc_a1_ = 0.0f;
    float dc_x1_ = 0.0f;
    float dc_y1_ = 0.0f;

    // Pitch bandpass: causal 1st-order HPF (65 Hz) + 2nd-order Butterworth LPF (750 Hz).
    float pitch_hpf_b0_ = 1.0f;
    float pitch_hpf_b1_ = -1.0f;
    float pitch_hpf_a1_ = 0.0f;
    float pitch_hpf_x1_ = 0.0f;
    float pitch_hpf_y1_ = 0.0f;
    Biquad pitch_lpf_{};

    // High-band energy filter (>2500 Hz) for breathiness blend.
    Biquad breath_hpf_{};

    // Pre-emphasis and 3+4 formant subband biquads (F1: 320, 520, 760 Hz; F2: 900, 1450, 2150, 2750 Hz).
    float preemph_x1_ = 0.0f;
    std::array<Biquad, 3> f1_bands_{};
    std::array<Biquad, 4> f2_bands_{};
    std::array<float, 3> f1_energy_{};
    std::array<float, 4> f2_energy_{};

    // Mirrored causal ring buffer for contiguous zero-allocation CMNDF slices.
    std::array<float, 2 * kRingCapacity> bp_ring_{};
    std::array<float, kMaxTau + 1> cmndf_{};
    size_t write_pos_ = 0;

    // CMNDF sizing parameters.
    int window_size_ = 160;
    int hop_size_ = 24;
    int tau_min_ = 60;
    int tau_max_ = 640;
    int hop_counter_ = 0;
    int formant_hop_counter_ = 0;
    int marginal_samples_ = 0;
    int marginal_threshold_samples_ = 96;
    int active_samples_ = 0;
    int onset_assist_samples_ = 0;
    int voiced_age_samples_ = 0;
    int onset_snap_window_samples_ = 480;

    // Time constants & thresholds.
    float alpha_rms_ = 0.0f;
    float alpha_fast_ = 0.0f;
    float alpha_slow_ = 0.0f;
    float alpha_f0_slew_ = 0.0f;
    float alpha_formant_ = 0.0f;
    float alpha_formant_hop_ = 0.0f;
    float alpha_accent_ = 0.0f;
    float enter_rms_thresh_ = 0.0f;
    float exit_rms_thresh_ = 0.0f;
    float snap_rms_thresh_ = 0.0f;
    float active_rms_thresh_ = 0.0f;

    // Dynamic states.
    float voiced_ms_ = 0.0f;
    float bp_ms_ = 0.0f;
    float fast_ms_ = 0.0f;
    float slow_ms_ = 0.0f;
    float high_ms_ = 0.0f;
    float env_ = 0.0f;
    float bp_rms_ = 0.0f;
    float min_env_while_unvoiced_ = 0.0f;
    float guard_min_env_ = 0.0f;

    bool voiced_ = false;
    bool pending_new_onset_ = false;
    bool post_suppress_guard_ = false;
    float d_prime_min_ = 1.0f;
    float f0_target_ = 110.0f;
    float f0_hz_ = 110.0f;
    float noisiness_ = 0.0f;
    float accent_ = 0.0f;
    float f1_hz_ = 500.0f;
    float f2_hz_ = 1500.0f;
};

}  // namespace vt
