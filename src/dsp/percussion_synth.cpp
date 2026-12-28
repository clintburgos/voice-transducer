// Generates deterministic clickless membranophone kick, body-plus-noise snare, and PolyBLEP metallic hi-hat voices driven by tracked velocity and noisiness.

#include "dsp/percussion_synth.hpp"

#include <algorithm>
#include <cmath>

namespace vt {

namespace {

inline constexpr uint32_t kKickSeed = 0x13572468u;
inline constexpr uint32_t kSnareSeed = 0x9E3779B9u;
inline constexpr uint32_t kHatSeed = 0xA5A5F0F0u;
inline constexpr std::array<float, 6> kHatBaseFreqs = {205.0f, 304.0f, 370.0f, 523.0f, 640.0f, 800.0f};

inline float exp_decay(float tau_sec, float fs) noexcept {
    return std::exp(-1.0f / std::max(1.0f, tau_sec * fs));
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

inline float poly_blep_square(float phase, float dt) noexcept {
    float v = (phase < 0.5f) ? 1.0f : -1.0f;
    v += poly_blep(phase, dt);
    float phase_fall = phase + 0.5f;
    if (phase_fall >= 1.0f) {
        phase_fall -= 1.0f;
    }
    v -= poly_blep(phase_fall, dt);
    return v;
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

inline void design_lpf(float fc, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 20.0f, 0.42f * fs);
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

inline void design_bpf_q(float fc, float q, float fs, float& b0, float& b1, float& b2, float& a1, float& a2) noexcept {
    const float clamped_fc = clampf(fc, 20.0f, 0.42f * fs);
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

PercussionSynth::PercussionSynth() noexcept {
    configure(kDefaultSampleRate);
}

void PercussionSynth::configure(float sample_rate,
                                float kick_freq_hz,
                                float kick_decay_ms,
                                float snare_freq_hz,
                                float snare_decay_ms,
                                float hat_decay_ms) noexcept {
    sample_rate_ = std::isfinite(sample_rate) ? clampf(sample_rate, kMinSampleRate, kMaxSampleRate) : kDefaultSampleRate;
    ramp_samples_ = std::max(1, static_cast<int>(std::lround(0.00075f * sample_rate_)));
    kick_base_freq_ = std::isfinite(kick_freq_hz) ? clampf(kick_freq_hz, 25.0f, 120.0f) : 48.0f;
    snare_base_freq_ = std::isfinite(snare_freq_hz) ? clampf(snare_freq_hz, 100.0f, 400.0f) : 185.0f;
    const float k_dec_s = std::isfinite(kick_decay_ms) ? clampf(kick_decay_ms * 0.001f, 0.030f, 0.600f) : 0.140f;
    const float s_dec_s = std::isfinite(snare_decay_ms) ? clampf(snare_decay_ms * 0.001f, 0.020f, 0.400f) : 0.075f;
    hat_base_decay_s_ = std::isfinite(hat_decay_ms) ? clampf(hat_decay_ms * 0.001f, 0.010f, 0.200f) : 0.038f;

    // Kick coefficients: tau_p = 18 ms, tau_a = k_dec_s (default 140 ms), 2 ms bandpassed click (~1.8 kHz).
    kick_pitch_decay_ = exp_decay(0.018f, sample_rate_);
    kick_amp_decay_ = exp_decay(k_dec_s, sample_rate_);
    kick_click_decay_ = exp_decay(0.002f, sample_rate_);
    design_bpf_q(1800.0f, 1.4f, sample_rate_,
                 kick_click_bpf_.b0, kick_click_bpf_.b1, kick_click_bpf_.b2,
                 kick_click_bpf_.a1, kick_click_bpf_.a2);

    // Snare coefficients: body tau = 42 ms, noise 1.2-7 kHz tau = s_dec_s (default 75 ms).
    snare_body_decay_ = exp_decay(std::max(0.015f, s_dec_s * 0.56f), sample_rate_);
    snare_noise_decay_ = exp_decay(s_dec_s, sample_rate_);
    design_hpf(1200.0f, sample_rate_,
               snare_noise_hpf_.b0, snare_noise_hpf_.b1, snare_noise_hpf_.b2,
               snare_noise_hpf_.a1, snare_noise_hpf_.a2);
    design_lpf(7000.0f, sample_rate_,
               snare_noise_lpf_.b0, snare_noise_lpf_.b1, snare_noise_lpf_.b2,
               snare_noise_lpf_.a1, snare_noise_lpf_.a2);

    // Hi-Hat coefficients: 6-oscillator cluster scaled safely below 0.42 * fs, > 6 kHz HPF.
    const float max_hat_freq = 0.42f * sample_rate_;
    for (size_t i = 0; i < 6; ++i) {
        hat_freqs_[i] = std::min(kHatBaseFreqs[i], max_hat_freq);
    }
    design_hpf(6000.0f, sample_rate_,
               hat_hpf_.b0, hat_hpf_.b1, hat_hpf_.b2,
               hat_hpf_.a1, hat_hpf_.a2);
    hat_decay_ = exp_decay(hat_base_decay_s_, sample_rate_);

    reset();
}

void PercussionSynth::set_tuning(float kick_freq_hz,
                                 float kick_decay_ms,
                                 float snare_freq_hz,
                                 float snare_decay_ms,
                                 float hat_decay_ms) noexcept {
    kick_base_freq_ = std::isfinite(kick_freq_hz) ? clampf(kick_freq_hz, 25.0f, 120.0f) : 48.0f;
    snare_base_freq_ = std::isfinite(snare_freq_hz) ? clampf(snare_freq_hz, 100.0f, 400.0f) : 185.0f;
    const float k_dec_s = std::isfinite(kick_decay_ms) ? clampf(kick_decay_ms * 0.001f, 0.030f, 0.600f) : 0.140f;
    const float s_dec_s = std::isfinite(snare_decay_ms) ? clampf(snare_decay_ms * 0.001f, 0.020f, 0.400f) : 0.075f;
    hat_base_decay_s_ = std::isfinite(hat_decay_ms) ? clampf(hat_decay_ms * 0.001f, 0.010f, 0.200f) : 0.038f;
    kick_amp_decay_ = exp_decay(k_dec_s, sample_rate_);
    snare_body_decay_ = exp_decay(std::max(0.015f, s_dec_s * 0.56f), sample_rate_);
    snare_noise_decay_ = exp_decay(s_dec_s, sample_rate_);
    hat_decay_ = exp_decay(hat_base_decay_s_, sample_rate_);
}

void PercussionSynth::reset() noexcept {
    kick_rng_ = kKickSeed;
    snare_rng_ = kSnareSeed;
    hat_rng_ = kHatSeed;

    kick_active_ = false;
    kick_phase_ = 0.0f;
    kick_pitch_env_ = 0.0f;
    kick_amp_env_ = 0.0f;
    kick_click_env_ = 0.0f;
    kick_vel_ = 0.0f;
    kick_click_bpf_.reset_state();
    kick_ramp_.reset();

    snare_active_ = false;
    snare_phase1_ = 0.0f;
    snare_phase2_ = 0.0f;
    snare_body_env_ = 0.0f;
    snare_noise_env_ = 0.0f;
    snare_vel_ = 0.0f;
    snare_noisiness_ = 0.5f;
    snare_noise_hpf_.reset_state();
    snare_noise_lpf_.reset_state();
    snare_ramp_.reset();

    hat_active_ = false;
    hat_phases_.fill(0.0f);
    hat_env_ = 0.0f;
    hat_vel_ = 0.0f;
    hat_noisiness_ = 0.5f;
    hat_decay_ = exp_decay(hat_base_decay_s_, sample_rate_);
    hat_hpf_.reset_state();
    hat_ramp_.reset();

    last_kick_ = StereoSample{};
    last_snare_ = StereoSample{};
    last_hat_ = StereoSample{};
}

void PercussionSynth::trigger(const PercussionFeatures& feat) noexcept {
    if (!feat.triggered || feat.drum == DrumClass::None) {
        return;
    }

    const float vel = std::isfinite(feat.velocity) ? clampf(feat.velocity, 0.02f, 1.0f) : 0.5f;
    const float noisiness = std::isfinite(feat.noisiness) ? clampf(feat.noisiness, 0.0f, 1.0f) : 0.5f;
    const float transient = std::isfinite(feat.transient) ? clampf(feat.transient, 0.0f, 1.0f) : 0.5f;

    switch (feat.drum) {
        case DrumClass::Kick: {
            kick_active_ = true;
            kick_phase_ = 0.0f;
            kick_pitch_env_ = 1.0f;
            kick_amp_env_ = 1.0f;
            kick_click_env_ = 0.6f + 0.4f * transient;
            kick_vel_ = vel;
            kick_ramp_.start(ramp_samples_);
            break;
        }
        case DrumClass::Snare: {
            snare_active_ = true;
            snare_phase1_ = 0.0f;
            snare_phase2_ = 0.0f;
            snare_body_env_ = 1.0f;
            snare_noise_env_ = 1.0f;
            snare_vel_ = vel;
            snare_noisiness_ = noisiness;
            snare_ramp_.start(ramp_samples_);
            break;
        }
        case DrumClass::HiHat: {
            hat_active_ = true;
            hat_phases_.fill(0.0f);
            hat_env_ = 1.0f;
            hat_vel_ = vel;
            hat_noisiness_ = noisiness;
            const float scale = hat_base_decay_s_ / 0.038f;
            const float tau = clampf((0.028f + 0.027f * clampf(0.55f * noisiness + 0.45f * vel, 0.0f, 1.0f)) * scale, 0.008f, 0.300f);
            hat_decay_ = exp_decay(tau, sample_rate_);
            hat_ramp_.start(ramp_samples_);
            break;
        }
        case DrumClass::None:
            break;
    }
}

StereoSample PercussionSynth::process_sample() noexcept {
    last_kick_ = StereoSample{};
    last_snare_ = StereoSample{};
    last_hat_ = StereoSample{};

    // 1. Kick voice: decaying sine (base+107 -> base Hz) + 2 ms bandpassed click + tanh drive.
    if (kick_active_) {
        const float freq = clampf(kick_base_freq_ + 107.0f * kick_pitch_env_, 20.0f, 0.42f * sample_rate_);
        kick_phase_ += freq / sample_rate_;
        if (kick_phase_ >= 1.0f) {
            kick_phase_ -= 1.0f;
        }

        const float body = std::sin(kTwoPi * kick_phase_) * kick_amp_env_;
        const float click_noise = next_bipolar_noise(kick_rng_);
        const float click = kick_click_bpf_.process(click_noise) * kick_click_env_ * 0.75f;

        const float drive = 1.5f + 0.9f * kick_vel_;
        const float driven = std::tanh(drive * (body + 0.45f * click)) * (0.68f * kick_vel_);
        const float side = 0.06f * click * kick_vel_;

        last_kick_ = kick_ramp_.apply(StereoSample{driven + side, driven - side});

        kick_pitch_env_ *= kick_pitch_decay_;
        kick_amp_env_ *= kick_amp_decay_;
        kick_click_env_ *= kick_click_decay_;
        flush_denormal(kick_pitch_env_);
        flush_denormal(kick_amp_env_);
        flush_denormal(kick_click_env_);

        if (kick_amp_env_ < 1e-5f && kick_click_env_ < 1e-5f && kick_ramp_.remaining == 0) {
            kick_active_ = false;
            kick_ramp_.last_l = 0.0f;
            kick_ramp_.last_r = 0.0f;
        }
    }

    // 2. Snare voice: dual-sine body (base + 1.78*base) + 1.2-7 kHz noise.
    if (snare_active_) {
        const float dt1 = clampf(snare_base_freq_ / sample_rate_, 0.0f, 0.42f);
        const float dt2 = clampf((snare_base_freq_ * (330.0f / 185.0f)) / sample_rate_, 0.0f, 0.42f);
        snare_phase1_ += dt1;
        snare_phase2_ += dt2;
        if (snare_phase1_ >= 1.0f) {
            snare_phase1_ -= 1.0f;
        }
        if (snare_phase2_ >= 1.0f) {
            snare_phase2_ -= 1.0f;
        }

        const float body = (0.65f * std::sin(kTwoPi * snare_phase1_) +
                            0.35f * std::sin(kTwoPi * snare_phase2_)) * snare_body_env_;
        const float raw_noise = next_bipolar_noise(snare_rng_);
        const float prev_bp_noise = snare_noise_lpf_.y1;
        const float bp_noise = snare_noise_lpf_.process(snare_noise_hpf_.process(raw_noise));
        const float noise_gain = (0.55f + 0.55f * snare_noisiness_) * snare_noise_env_;
        const float noise = bp_noise * noise_gain;

        const float center = (0.45f * body + 0.55f * noise) * (0.72f * snare_vel_);
        // Subtle mono-compatible stereo spread using 1-sample bandpassed difference.
        const float side = 0.08f * (bp_noise - prev_bp_noise) * noise_gain * snare_vel_;

        last_snare_ = snare_ramp_.apply(StereoSample{center + side, center - side});

        snare_body_env_ *= snare_body_decay_;
        snare_noise_env_ *= snare_noise_decay_;
        flush_denormal(snare_body_env_);
        flush_denormal(snare_noise_env_);

        if (snare_body_env_ < 1e-5f && snare_noise_env_ < 1e-5f && snare_ramp_.remaining == 0) {
            snare_active_ = false;
            snare_ramp_.last_l = 0.0f;
            snare_ramp_.last_r = 0.0f;
        }
    }

    // 3. Hi-Hat voice: 6-oscillator PolyBLEP square cluster + > 6 kHz noise.
    if (hat_active_) {
        float sq_sum = 0.0f;
        for (size_t i = 0; i < 6; ++i) {
            const float dt = clampf(hat_freqs_[i] / sample_rate_, 0.0f, 0.42f);
            hat_phases_[i] += dt;
            if (hat_phases_[i] >= 1.0f) {
                hat_phases_[i] -= 1.0f;
            }
            sq_sum += poly_blep_square(hat_phases_[i], dt);
        }
        const float metallic = sq_sum * (1.0f / 6.0f);
        const float raw_noise = next_bipolar_noise(hat_rng_);
        const float mixed_exc = (1.8f * (1.0f - 0.35f * hat_noisiness_) * metallic) +
                                ((0.45f + 0.55f * hat_noisiness_) * raw_noise);
        const float filtered_prev = hat_hpf_.y1;
        const float filtered = hat_hpf_.process(mixed_exc);
        const float center = filtered * hat_env_ * (0.60f * hat_vel_);
        // Subtle mono-compatible stereo shimmer strictly above 6 kHz.
        const float side = 0.08f * (filtered - filtered_prev) * hat_env_ * hat_vel_;

        last_hat_ = hat_ramp_.apply(StereoSample{center + side, center - side});

        hat_env_ *= hat_decay_;
        flush_denormal(hat_env_);

        if (hat_env_ < 1e-5f && hat_ramp_.remaining == 0) {
            hat_active_ = false;
            hat_ramp_.last_l = 0.0f;
            hat_ramp_.last_r = 0.0f;
        }
    }

    return StereoSample{last_kick_.l + last_snare_.l + last_hat_.l,
                        last_kick_.r + last_snare_.r + last_hat_.r};
}

}  // namespace vt
