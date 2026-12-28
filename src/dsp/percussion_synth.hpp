#pragma once
// Generates deterministic clickless membranophone kick, body-plus-noise snare, and PolyBLEP metallic hi-hat voices driven by tracked velocity and noisiness.

#include "dsp/types.hpp"

#include <array>

namespace vt {

class PercussionSynth {
public:
    PercussionSynth() noexcept;

    void configure(float sample_rate,
                   float kick_freq_hz = 48.0f,
                   float kick_decay_ms = 140.0f,
                   float snare_freq_hz = 185.0f,
                   float snare_decay_ms = 75.0f,
                   float hat_decay_ms = 38.0f) noexcept;
    void set_tuning(float kick_freq_hz,
                    float kick_decay_ms,
                    float snare_freq_hz,
                    float snare_decay_ms,
                    float hat_decay_ms) noexcept;
    void reset() noexcept;
    void trigger(const PercussionFeatures& feat) noexcept;
    StereoSample process_sample() noexcept;

    StereoSample last_kick() const noexcept { return last_kick_; }
    StereoSample last_snare() const noexcept { return last_snare_; }
    StereoSample last_hat() const noexcept { return last_hat_; }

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

    struct RetriggerRamp {
        int remaining = 0;
        int total = 1;
        float hold_l = 0.0f;
        float hold_r = 0.0f;
        float last_l = 0.0f;
        float last_r = 0.0f;

        void reset() noexcept {
            remaining = 0;
            hold_l = 0.0f;
            hold_r = 0.0f;
            last_l = 0.0f;
            last_r = 0.0f;
        }

        void start(int ramp_samples) noexcept {
            total = (ramp_samples > 1) ? ramp_samples : 1;
            remaining = total;
            hold_l = last_l;
            hold_r = last_r;
        }

        StereoSample apply(StereoSample next_sample) noexcept {
            StereoSample out = next_sample;
            if (remaining > 0) {
                const float alpha = static_cast<float>(total - remaining + 1) / static_cast<float>(total);
                const float inv_alpha = 1.0f - alpha;
                out.l = hold_l * inv_alpha + next_sample.l * alpha;
                out.r = hold_r * inv_alpha + next_sample.r * alpha;
                --remaining;
                flush_denormal(out.l);
                flush_denormal(out.r);
            }
            last_l = out.l;
            last_r = out.r;
            return out;
        }
    };

    float sample_rate_ = kDefaultSampleRate;
    int ramp_samples_ = 36;  // 0.75 ms @ 48 kHz
    float kick_base_freq_ = 48.0f;
    float snare_base_freq_ = 185.0f;
    float hat_base_decay_s_ = 0.038f;
    StereoSample last_kick_{};
    StereoSample last_snare_{};
    StereoSample last_hat_{};

    // Fixed deterministic xorshift32 PRNG states per voice.
    uint32_t kick_rng_ = 0x13572468u;
    uint32_t snare_rng_ = 0x9E3779B9u;
    uint32_t hat_rng_ = 0xA5A5F0F0u;

    // Kick voice state (155 -> 48 Hz, tau_p = 18 ms, tau_a = 140 ms + 2 ms click + tanh drive).
    bool kick_active_ = false;
    float kick_phase_ = 0.0f;
    float kick_pitch_env_ = 0.0f;
    float kick_amp_env_ = 0.0f;
    float kick_click_env_ = 0.0f;
    float kick_vel_ = 0.0f;
    float kick_pitch_decay_ = 0.0f;
    float kick_amp_decay_ = 0.0f;
    float kick_click_decay_ = 0.0f;
    Biquad kick_click_bpf_{};
    RetriggerRamp kick_ramp_{};

    // Snare voice state (185 + 330 Hz tau = 42 ms + 1.2-7 kHz noise tau = 75 ms).
    bool snare_active_ = false;
    float snare_phase1_ = 0.0f;
    float snare_phase2_ = 0.0f;
    float snare_body_env_ = 0.0f;
    float snare_noise_env_ = 0.0f;
    float snare_vel_ = 0.0f;
    float snare_noisiness_ = 0.5f;
    float snare_body_decay_ = 0.0f;
    float snare_noise_decay_ = 0.0f;
    Biquad snare_noise_hpf_{};
    Biquad snare_noise_lpf_{};
    RetriggerRamp snare_ramp_{};

    // Hi-Hat voice state (6-oscillator PolyBLEP square cluster + > 6 kHz noise, tau = 28-55 ms).
    bool hat_active_ = false;
    std::array<float, 6> hat_phases_{};
    std::array<float, 6> hat_freqs_{};
    float hat_env_ = 0.0f;
    float hat_vel_ = 0.0f;
    float hat_noisiness_ = 0.5f;
    float hat_decay_ = 0.0f;
    Biquad hat_hpf_{};
    RetriggerRamp hat_ramp_{};
};

}  // namespace vt
