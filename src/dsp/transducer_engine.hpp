#pragma once
// Coordinates the zero-allocation causal dual-path DSP graph per sample/block, passing percussion suppression into the tonal tracker.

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
    void set_bypass(bool bypass) noexcept { cfg_.bypass = bypass; }
    void set_perc_mute(bool mute) noexcept { cfg_.perc_mute = mute; }
    void set_tonal_mute(bool mute) noexcept { cfg_.tonal_mute = mute; }
    void set_perc_level(float level) noexcept;
    void set_tonal_level(float level) noexcept;
    void set_sub_level(float level) noexcept;
    void set_tonal_only(bool tonal_only) noexcept { cfg_.tonal_only = tonal_only; }
    void set_perc_only(bool perc_only) noexcept { cfg_.perc_only = perc_only; }
    void set_allow_overlap(bool allow) noexcept { cfg_.allow_overlap = allow; }

    StereoSample process_sample(float x) noexcept;
    StereoSample process_sample_stems(float x, StemOutputs& stems) noexcept;
    void process_block(const float* mono_in, float* stereo_out, size_t frames) noexcept;

    const PercussionFeatures& last_percussion() const noexcept { return last_perc_; }
    const TonalFeatures& last_tonal() const noexcept { return last_tonal_; }
    const SafetyMetrics& safety_metrics() const noexcept { return safety_mixer_.metrics(); }
    float sample_rate() const noexcept { return cfg_.sample_rate; }
    const EngineConfig& config() const noexcept { return cfg_; }

private:
    EngineConfig cfg_{};
    float gate_lin_thresh_ = 0.0f;
    float gate_env_ = 0.0f;
    float gate_gain_ = 1.0f;
    float gate_attack_ = 0.0f;
    float gate_release_ = 0.0f;
    PercussionTracker perc_tracker_{};
    TonalTracker tonal_tracker_{};
    PercussionSynth perc_synth_{};
    TonalSynth tonal_synth_{};
    SafetyMixer safety_mixer_{};

    PercussionFeatures last_perc_{};
    TonalFeatures last_tonal_{};
};

}  // namespace vt
