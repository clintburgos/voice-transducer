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

void TonalSynth::configure(float sample_rate,
                           SynthVoice voice,
                           float formant_shift,
                           float resonator_q_scale,
                           float breath_gain,
                           bool breath_bypass,
                           float sub_level,
                           float drone_hz,
                           float drone_level,
                           float drone_ratio) noexcept {
    sample_rate_ = std::isfinite(sample_rate) ? clampf(sample_rate, kMinSampleRate, kMaxSampleRate) : kDefaultSampleRate;
    voice_ = voice;
    formant_shift_ = std::isfinite(formant_shift) ? clampf(formant_shift, 0.5f, 2.0f) : 1.0f;
    q_scale_ = std::isfinite(resonator_q_scale) ? clampf(resonator_q_scale, 0.25f, 4.0f) : 1.0f;
    breath_gain_ = std::isfinite(breath_gain) ? clampf(breath_gain, 0.0f, 2.0f) : 1.0f;
    breath_bypass_ = breath_bypass;
    set_sub_level(sub_level);
    set_drone(drone_hz, drone_level, drone_ratio);

    alpha_attack_ = calc_ema_alpha(0.005f, sample_rate_);   // 5 ms attack
    alpha_release_ = calc_ema_alpha(0.025f, sample_rate_); // 25 ms release

    design_hpf(2500.0f, sample_rate_,
               breath_hpf_.b0, breath_hpf_.b1, breath_hpf_.b2,
               breath_hpf_.a1, breath_hpf_.a2);

    reset();
}

void TonalSynth::set_formant_shift(float shift) noexcept {
    formant_shift_ = std::isfinite(shift) ? clampf(shift, 0.5f, 2.0f) : 1.0f;
}

void TonalSynth::set_resonator_q_scale(float q_scale) noexcept {
    q_scale_ = std::isfinite(q_scale) ? clampf(q_scale, 0.25f, 4.0f) : 1.0f;
}

void TonalSynth::set_breath_gain(float gain) noexcept {
    breath_gain_ = std::isfinite(gain) ? clampf(gain, 0.0f, 2.0f) : 1.0f;
}

void TonalSynth::set_sub_level(float sub_level) noexcept {
    sub_level_ = std::isfinite(sub_level) ? clampf(sub_level, 0.0f, 2.0f) : 0.25f;
}

void TonalSynth::set_drone(float drone_hz, float drone_level, float drone_ratio) noexcept {
    drone_hz_ = (std::isfinite(drone_hz) && drone_hz > 0.0f)
                    ? clampf(drone_hz, 30.0f, 0.40f * sample_rate_)
                    : 0.0f;
    drone_level_ = std::isfinite(drone_level) ? clampf(drone_level, 0.0f, 1.0f) : 0.0f;
    drone_ratio_ = std::isfinite(drone_ratio) ? clampf(drone_ratio, 1.0f, 2.0f) : 1.5f;
}

void TonalSynth::reset() noexcept {
    rng_state_ = kTonalSeed;
    phase_ = 0.0f;
    sub_phase_ = 0.0f;
    drone_phase_ = 0.0f;
    drone_fifth_phase_ = 0.0f;
    amp_env_ = 0.0f;
    unvoiced_env_ = 0.0f;
    breath_hpf_.reset_state();
    svf_f1_.reset();
    svf_f2_.reset();
}

float TonalSynth::process_drone_sample() noexcept {
    if (drone_hz_ <= 0.0f || drone_level_ <= 0.0f) {
        return 0.0f;
    }
    drone_phase_ += clampf(drone_hz_ / sample_rate_, 0.0f, 0.42f);
    if (drone_phase_ >= 1.0f) {
        drone_phase_ -= 1.0f;
    }
    drone_fifth_phase_ += clampf((drone_ratio_ * drone_hz_) / sample_rate_, 0.0f, 0.42f);
    if (drone_fifth_phase_ >= 1.0f) {
        drone_fifth_phase_ -= 1.0f;
    }
    const float sa = std::sin(kTwoPi * drone_phase_) + 0.25f * std::sin(kTwoPi * 2.0f * drone_phase_);
    const float pa = 0.55f * std::sin(kTwoPi * drone_fifth_phase_);
    float out = (sa + pa) * (0.35f * drone_level_);
    flush_denormal(out);
    return out;
}

StereoSample TonalSynth::process_sample(const TonalFeatures& feat, bool include_drone) noexcept {
    const float f0 = std::isfinite(feat.f0_hz) ? clampf(feat.f0_hz, 25.0f, 0.42f * sample_rate_) : 110.0f;
    const float raw_env = std::isfinite(feat.env) ? clampf(feat.env, 0.0f, 1.0f) : 0.0f;
    const float env_target = feat.voiced ? raw_env : 0.0f;
    const float noisiness = std::isfinite(feat.noisiness) ? clampf(feat.noisiness, 0.0f, 1.0f) : 0.0f;
    const float accent = std::isfinite(feat.accent) ? clampf(feat.accent, 0.0f, 1.0f) : 0.0f;
    const float f1_hz = std::isfinite(feat.f1_hz) ? clampf(feat.f1_hz * formant_shift_, 80.0f, 0.42f * sample_rate_) : 500.0f;
    const float f2_hz = std::isfinite(feat.f2_hz) ? clampf(feat.f2_hz * formant_shift_, 80.0f, 0.42f * sample_rate_) : 1500.0f;

    // 1. Smoothed amplitude envelope (5 ms attack / 25 ms release) for voiced and unvoiced breath-bypass paths.
    const float alpha = (env_target > amp_env_) ? alpha_attack_ : alpha_release_;
    amp_env_ += alpha * (env_target - amp_env_);
    flush_denormal(amp_env_);

    const float unvoiced_target = (breath_bypass_ && !feat.voiced) ? raw_env : 0.0f;
    const float unvoiced_alpha = (unvoiced_target > unvoiced_env_) ? alpha_attack_ : alpha_release_;
    unvoiced_env_ += unvoiced_alpha * (unvoiced_target - unvoiced_env_);
    flush_denormal(unvoiced_env_);

    // 2. Phase-continuous oscillator voice + sub-sine + HPF breath noise (> 2.5 kHz).
    const float dt = clampf(f0 / sample_rate_, 0.0f, 0.42f);
    phase_ += dt;
    if (phase_ >= 1.0f) {
        phase_ -= 1.0f;
    }
    sub_phase_ += 0.5f * dt;
    if (sub_phase_ >= 1.0f) {
        sub_phase_ -= 1.0f;
    }

    // Smoothly fade -1 octave sub-sine out below ~28 Hz so 35 Hz lip rolls avoid 17.5 Hz sub-audible rumble.
    const float sub_hz = 0.5f * f0;
    const float sub_t = clampf((sub_hz - 25.0f) / 7.0f, 0.0f, 1.0f);
    const float sub_fade = sub_t * sub_t * (3.0f - 2.0f * sub_t);
    const float sub = sub_level_ * sub_fade * std::sin(kTwoPi * sub_phase_);
    float harmonic_base = 0.0f;
    switch (voice_) {
        case SynthVoice::SawFormant: {
            const float saw = (2.0f * phase_ - 1.0f) - poly_blep(phase_, dt);
            harmonic_base = saw + sub;
            break;
        }
        case SynthVoice::SubBass: {
            const float fund = std::sin(kTwoPi * phase_);
            const float soft_saw = std::tanh(1.5f * ((2.0f * phase_ - 1.0f) - poly_blep(phase_, dt)));
            harmonic_base = 0.65f * fund + 0.35f * soft_saw + sub;
            break;
        }
        case SynthVoice::WarmKeys: {
            const float s1 = std::sin(kTwoPi * phase_);
            const float s2 = 0.45f * std::sin(kTwoPi * 2.0f * phase_);
            const float s3 = 0.18f * std::sin(kTwoPi * 3.0f * phase_);
            harmonic_base = (s1 + s2 + s3) * 0.85f + sub;
            break;
        }
        case SynthVoice::Harmonic: {
            const float s1 = 0.30f * std::sin(kTwoPi * phase_);
            const float s2 = 0.22f * std::sin(kTwoPi * 2.0f * phase_);
            const float s3 = 0.16f * std::sin(kTwoPi * 3.0f * phase_);
            const float s4 = 0.12f * std::sin(kTwoPi * 4.0f * phase_);
            // Strong in-phase PolyBLEP saw bed ensures 45-75 Hz throat fundamentals clearly excite F1 (260-850 Hz) and F2 (650-3000 Hz).
            const float saw_pos = (1.0f - 2.0f * phase_) + poly_blep(phase_, dt);
            harmonic_base = s1 + s2 + s3 + s4 + 0.85f * saw_pos + sub;
            break;
        }
        case SynthVoice::DroneOnly: {
            harmonic_base = 0.0f;
            break;
        }
    }

    const float raw_noise = next_bipolar_noise(rng_state_);
    const float breath_src = breath_hpf_.process(raw_noise) * 0.35f * breath_gain_;
    const float breath = breath_src * noisiness;

    // 3. Parallel 0-dB-peak ZDF/TPT SVF F1/F2 resonators + direct harmonic warmth (0.20).
    // In breath-bypass mode, route broadband noise scaled by smoothed unvoiced_env_ through F1/F2 so whispers morph vowels.
    const float whisper_exc = raw_noise * unvoiced_env_ * (2.2f * breath_gain_);
    const float voiced_exc = (harmonic_base + breath) * amp_env_;
    const float excitation = voiced_exc + whisper_exc;
    const float q1 = kQ1 * q_scale_;
    const float q2 = kQ2 * q_scale_;
    const float bp1 = svf_f1_.process_bp_0db(excitation, f1_hz, q1, sample_rate_);
    const float bp2 = svf_f2_.process_bp_0db(excitation, f2_hz, q2, sample_rate_);

    const float accent_gain = (1.0f + 0.35f * accent) * 1.15f;
    const float formant_boost = (voice_ == SynthVoice::Harmonic) ? 1.6f : 1.0f;
    const float direct_weight = (voice_ == SynthVoice::Harmonic) ? 0.10f : 0.20f;
    const float voiced_center = (0.60f * formant_boost * bp1 + 0.50f * formant_boost * bp2 + direct_weight * harmonic_base * amp_env_) * accent_gain;
    // Tiny air shimmer so unvoiced output stays dominated by F1/F2 vowel formants.
    const float whisper_air = breath_src * unvoiced_env_ * 0.03f;
    float center = voiced_center + whisper_air;
    // Subtle mono-compatible stereo formant spread: 0.5*(L+R) == center.
    const float side = (0.08f * (bp2 - bp1) + 0.04f * (breath * amp_env_)) * accent_gain;

    // 4. Optional continuous Sa/Pa tonic drone (root + companion interval).
    if (include_drone) {
        center += process_drone_sample();
    }

    float out_l = center + side;
    float out_r = center - side;
    flush_denormal(out_l);
    flush_denormal(out_r);
    return StereoSample{out_l, out_r};
}

}  // namespace vt
