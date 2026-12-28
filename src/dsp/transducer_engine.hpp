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

    StereoSample process_sample(float x) noexcept;
    void process_block(const float* mono_in, float* stereo_out, size_t frames) noexcept;

    const PercussionFeatures& last_percussion() const noexcept { return last_perc_; }
    const TonalFeatures& last_tonal() const noexcept { return last_tonal_; }
    const SafetyMetrics& safety_metrics() const noexcept { return safety_mixer_.metrics(); }
    float sample_rate() const noexcept { return cfg_.sample_rate; }

private:
    EngineConfig cfg_{};
    PercussionTracker perc_tracker_{};
    TonalTracker tonal_tracker_{};
    PercussionSynth perc_synth_{};
    TonalSynth tonal_synth_{};
    SafetyMixer safety_mixer_{};

    PercussionFeatures last_perc_{};
    TonalFeatures last_tonal_{};
};

}  // namespace vt
