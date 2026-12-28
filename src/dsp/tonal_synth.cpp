// Generates an expressive phase-continuous harmonic + breath-noise tonal voice shaped by 0-dB-peak ZDF/TPT SVF F1/F2 vowel resonators and amplitude/accent controls.

#include "dsp/tonal_synth.hpp"

#include <algorithm>
#include <cmath>

namespace vt {

namespace {

inline constexpr uint32_t kTonalSeed = 0x4F1BBCDCu;
inline constexpr float kQ1 = 4.8f;
inline constexpr float kQ2 = 6.5f;

inline float calc_ema_alpha(float tau_sec, float fs) noexcept {
    return 1.0f - std::exp(-1.0f / std::max(1.0f, tau_sec * fs));
}

inline float poly_blep(float t, float dt) noexcept {
    if (t < dt) {
        const float x = t / dt;
        return x + x - x * x - 1.0f;
    }
    if (t > 1.0f - dt) {
        const float x = (t - 1.0f) / dt;
        return x * x + x + x + 1.0f;
    }
    return 0.0f;
}

inline void design_hpf(float fc, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 20.0f, 0.42f * fs);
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

}  // namespace

TonalSynth::TonalSynth() noexcept {
    configure(kDefaultSampleRate);
}

void TonalSynth::configure(float sample_rate) noexcept {
    sample_rate_ = std::isfinite(sample_rate) ? clampf(sample_rate, kMinSampleRate, kMaxSampleRate) : kDefaultSampleRate;

    alpha_attack_ = calc_ema_alpha(0.005f, sample_rate_);   // 5 ms attack
    alpha_release_ = calc_ema_alpha(0.025f, sample_rate_); // 25 ms release

    design_hpf(2500.0f, sample_rate_,
               breath_hpf_.b0, breath_hpf_.b1, breath_hpf_.b2,
               breath_hpf_.a1, breath_hpf_.a2);

    reset();
}

void TonalSynth::reset() noexcept {
    rng_state_ = kTonalSeed;
    phase_ = 0.0f;
    sub_phase_ = 0.0f;
    amp_env_ = 0.0f;
    breath_hpf_.reset_state();
    svf_f1_.reset();
    svf_f2_.reset();
}

StereoSample TonalSynth::process_sample(const TonalFeatures& feat) noexcept {
    const float f0 = std::isfinite(feat.f0_hz) ? clampf(feat.f0_hz, 40.0f, 0.42f * sample_rate_) : 110.0f;
    const float env_target = (feat.voiced && std::isfinite(feat.env)) ? clampf(feat.env, 0.0f, 1.0f) : 0.0f;
    const float noisiness = std::isfinite(feat.noisiness) ? clampf(feat.noisiness, 0.0f, 1.0f) : 0.0f;
    const float accent = std::isfinite(feat.accent) ? clampf(feat.accent, 0.0f, 1.0f) : 0.0f;
    const float f1_hz = std::isfinite(feat.f1_hz) ? clampf(feat.f1_hz, 80.0f, 0.42f * sample_rate_) : 500.0f;
    const float f2_hz = std::isfinite(feat.f2_hz) ? clampf(feat.f2_hz, 80.0f, 0.42f * sample_rate_) : 1500.0f;

    // 1. Smoothed amplitude envelope (5 ms attack / 25 ms release).
    const float alpha = (env_target > amp_env_) ? alpha_attack_ : alpha_release_;
    amp_env_ += alpha * (env_target - amp_env_);
    flush_denormal(amp_env_);

    // 2. Phase-continuous PolyBLEP sawtooth + sub-sine (0.5 * f0, level 0.25) + HPF breath noise (> 2.5 kHz).
    const float dt = clampf(f0 / sample_rate_, 0.0f, 0.42f);
    phase_ += dt;
    if (phase_ >= 1.0f) {
        phase_ -= 1.0f;
    }
    const float saw = (2.0f * phase_ - 1.0f) - poly_blep(phase_, dt);

    sub_phase_ += 0.5f * dt;
    if (sub_phase_ >= 1.0f) {
        sub_phase_ -= 1.0f;
    }
    const float sub = 0.25f * std::sin(kTwoPi * sub_phase_);

    const float raw_noise = next_bipolar_noise(rng_state_);
    const float breath = breath_hpf_.process(raw_noise) * noisiness * 0.35f;

    const float harmonic_base = saw + sub;
    const float excitation = harmonic_base + breath;

    // 3. Parallel 0-dB-peak ZDF/TPT SVF F1/F2 resonators + direct harmonic warmth (0.20).
    const float bp1 = svf_f1_.process_bp_0db(excitation, f1_hz, kQ1, sample_rate_);
    const float bp2 = svf_f2_.process_bp_0db(excitation, f2_hz, kQ2, sample_rate_);

    const float shaped = 0.60f * bp1 + 0.50f * bp2 + 0.20f * harmonic_base;
    const float env_gain = amp_env_ * (1.0f + 0.35f * accent) * 1.15f;

    const float center = shaped * env_gain;
    // Subtle mono-compatible stereo formant spread: 0.5*(L+R) == center.
    const float side = (0.08f * (bp2 - bp1) + 0.04f * breath) * env_gain;

    float out_l = center + side;
    float out_r = center - side;
    flush_denormal(out_l);
    flush_denormal(out_r);
    return StereoSample{out_l, out_r};
}

}  // namespace vt
