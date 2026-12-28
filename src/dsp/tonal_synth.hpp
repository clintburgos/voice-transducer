#pragma once
// Generates an expressive phase-continuous harmonic + breath-noise tonal voice shaped by 0-dB-peak ZDF/TPT SVF F1/F2 vowel resonators and amplitude/accent controls.

#include "dsp/types.hpp"

namespace vt {

class TonalSynth {
public:
    TonalSynth() noexcept;

    void configure(float sample_rate,
                   SynthVoice voice = SynthVoice::SawFormant,
                   float formant_shift = 1.0f,
                   float resonator_q_scale = 1.0f,
                   float breath_gain = 1.0f,
                   bool breath_bypass = false,
                   float sub_level = 0.25f,
                   float drone_hz = 0.0f,
                   float drone_level = 0.0f,
                   float drone_ratio = 1.5f) noexcept;
    void set_voice(SynthVoice voice) noexcept { voice_ = voice; }
    void set_formant_shift(float shift) noexcept;
    void set_resonator_q_scale(float q_scale) noexcept;
    void set_breath_gain(float gain) noexcept;
    void set_breath_bypass(bool bypass) noexcept { breath_bypass_ = bypass; }
    void set_sub_level(float sub_level) noexcept;
    void set_drone(float drone_hz, float drone_level, float drone_ratio = 1.5f) noexcept;
    void reset() noexcept;
    float process_drone_sample() noexcept;
    StereoSample process_sample(const TonalFeatures& feat, bool include_drone = true) noexcept;

private:
    struct BiquadHpf {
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

    struct ZdfTptSvf {
        float ic1eq = 0.0f;
        float ic2eq = 0.0f;

        void reset() noexcept {
            ic1eq = 0.0f;
            ic2eq = 0.0f;
        }

        float process_bp_0db(float x, float fc_hz, float q, float sample_rate) noexcept {
            const float fc = clampf(fc_hz, 80.0f, 0.42f * sample_rate);
            const float g = std::tan(kPi * fc / sample_rate);
            const float k = 1.0f / std::max(0.5f, q);
            const float a1 = 1.0f / (1.0f + g * (g + k));
            const float a2 = g * a1;
            const float a3 = g * a2;

            const float v3 = x - ic2eq;
            const float v1 = a1 * ic1eq + a2 * v3;
            const float v2 = ic2eq + a2 * ic1eq + a3 * v3;

            ic1eq = 2.0f * v1 - ic1eq;
            ic2eq = 2.0f * v2 - ic2eq;
            if (!std::isfinite(ic1eq) || !std::isfinite(ic2eq)) {
                ic1eq = 0.0f;
                ic2eq = 0.0f;
                return 0.0f;
            }
            flush_denormal(ic1eq);
            flush_denormal(ic2eq);
            return k * v1;
        }
    };

    float sample_rate_ = kDefaultSampleRate;
    SynthVoice voice_ = SynthVoice::SawFormant;
    float formant_shift_ = 1.0f;
    float q_scale_ = 1.0f;
    float breath_gain_ = 1.0f;
    bool breath_bypass_ = false;
    float sub_level_ = 0.25f;
    float drone_hz_ = 0.0f;
    float drone_level_ = 0.0f;
    float drone_ratio_ = 1.5f;
    uint32_t rng_state_ = 0x4F1BBCDCu;

    float phase_ = 0.0f;
    float sub_phase_ = 0.0f;
    float drone_phase_ = 0.0f;
    float drone_fifth_phase_ = 0.0f;
    float amp_env_ = 0.0f;
    float unvoiced_env_ = 0.0f;
    float alpha_attack_ = 0.0f;
    float alpha_release_ = 0.0f;

    BiquadHpf breath_hpf_{};
    ZdfTptSvf svf_f1_{};
    ZdfTptSvf svf_f2_{};
};

}  // namespace vt
