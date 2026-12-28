#pragma once
// Coordinates the zero-allocation causal dual-path DSP graph per sample/block with live parameter smoothing and click-free bypass.

#include "dsp/percussion_synth.hpp"
#include "dsp/percussion_tracker.hpp"
#include "dsp/safety_mixer.hpp"
#include "dsp/tonal_synth.hpp"
#include "dsp/tonal_tracker.hpp"
#include "dsp/types.hpp"

#include <cstddef>

namespace vt {

class TransducerEngine {
public:
    TransducerEngine() noexcept;

    void configure(const EngineConfig& cfg) noexcept;
    void reset() noexcept;

    void set_dry_mix(float dry_mix) noexcept;
    void set_input_gain(float gain_lin) noexcept;
    void set_output_trim(float trim_lin) noexcept;
    void set_bypass(bool bypass) noexcept { cfg_.bypass = bypass; }
    void set_bypass_mode(BypassMode mode) noexcept { cfg_.bypass_mode = mode; }
    void set_perc_mute(bool mute) noexcept { cfg_.perc_mute = mute; }
    void set_tonal_mute(bool mute) noexcept { cfg_.tonal_mute = mute; }
    void set_perc_level(float level) noexcept;
    void set_tonal_level(float level) noexcept;
    void set_sub_level(float level) noexcept;
    void set_tonal_only(bool tonal_only) noexcept { cfg_.tonal_only = tonal_only; }
    void set_perc_only(bool perc_only) noexcept { cfg_.perc_only = perc_only; }
    void set_allow_overlap(bool allow) noexcept { cfg_.allow_overlap = allow; }
    void set_voice(SynthVoice voice) noexcept;
    void set_formant_shift(float shift) noexcept;
    void set_resonator_q_scale(float q_scale) noexcept;
    void set_breath_gain(float gain) noexcept;
    void set_breath_bypass(bool bypass) noexcept;
    void set_drone(float drone_hz, float drone_level, float drone_ratio = 1.5f) noexcept;
    void set_drone_ratio(float drone_ratio) noexcept;
    void set_noise_gate_db(float gate_db) noexcept;
    void set_wind_hpf_hz(float hpf_hz) noexcept;
    void set_perc_thresh(float global_scale, float kick_scale, float snare_scale, float hat_scale) noexcept;
    void set_perc_cooldown_ms(float cooldown_ms) noexcept;
    void set_drum_tuning(float kick_hz, float kick_decay_ms,
                         float snare_hz, float snare_decay_ms,
                         float hat_decay_ms) noexcept;
    void set_tonal_thresholds_db(float enter_db, float exit_db) noexcept;
    void set_voicing_d_prime_exit(float d_prime_exit) noexcept;
    void set_f0_range(float min_f0_hz, float max_f0_hz) noexcept;

    StereoSample process_sample(float x) noexcept;
    StereoSample process_sample_stems(float x, StemOutputs& stems) noexcept;
    void process_block(const float* mono_in, float* stereo_out, size_t frames) noexcept;

    const PercussionFeatures& last_percussion() const noexcept { return last_perc_; }
    const TonalFeatures& last_tonal() const noexcept { return last_tonal_; }
    const SafetyMetrics& safety_metrics() const noexcept { return metrics_view_; }
    float last_x_clean() const noexcept { return last_x_clean_; }
    float last_gate_gain() const noexcept { return gate_gain_; }
    float last_gr_db() const noexcept { return safety_mixer_.last_gr_db(); }
    float last_d_prime_min() const noexcept { return tonal_tracker_.last_d_prime_min(); }
    float sample_rate() const noexcept { return cfg_.sample_rate; }
    const EngineConfig& config() const noexcept { return cfg_; }

private:
    EngineConfig cfg_{};
    float gate_lin_thresh_ = 0.0f;
    float gate_env_ = 0.0f;
    float gate_gain_ = 1.0f;
    float gate_attack_ = 0.0f;
    float gate_release_ = 0.0f;

    float param_alpha_ = 0.0f;
    float bypass_step_ = 0.0f;
    float bypass_wet_gain_ = 1.0f;
    float dry_mix_cur_ = 0.0f;
    float input_gain_cur_ = 1.0f;
    float perc_level_cur_ = 1.0f;
    float tonal_level_cur_ = 1.0f;
    float last_x_clean_ = 0.0f;
    float input_peak_abs_ = 0.0f;

    PercussionTracker perc_tracker_{};
    TonalTracker tonal_tracker_{};
    PercussionSynth perc_synth_{};
    TonalSynth tonal_synth_{};
    SafetyMixer safety_mixer_{};

    PercussionFeatures last_perc_{};
    TonalFeatures last_tonal_{};
    SafetyMetrics metrics_view_{};
};

}  // namespace vt
