// Coordinates the zero-allocation causal dual-path DSP graph per sample/block, passing percussion suppression into the tonal tracker.

#include "dsp/transducer_engine.hpp"

#include <cmath>

namespace vt {

TransducerEngine::TransducerEngine() noexcept {
    configure(EngineConfig{});
}

void TransducerEngine::configure(const EngineConfig& cfg) noexcept {
    cfg_.sample_rate = std::isfinite(cfg.sample_rate)
                           ? clampf(cfg.sample_rate, kMinSampleRate, kMaxSampleRate)
                           : kDefaultSampleRate;
    cfg_.dry_mix = std::isfinite(cfg.dry_mix) ? clampf(cfg.dry_mix, 0.0f, 1.0f) : 0.0f;

    perc_tracker_.configure(cfg_.sample_rate);
    tonal_tracker_.configure(cfg_.sample_rate);
    perc_synth_.configure(cfg_.sample_rate);
    tonal_synth_.configure(cfg_.sample_rate);
    safety_mixer_.reset();

    last_perc_ = PercussionFeatures{};
    last_tonal_ = TonalFeatures{};
}

void TransducerEngine::reset() noexcept {
    perc_tracker_.reset();
    tonal_tracker_.reset();
    perc_synth_.reset();
    tonal_synth_.reset();
    safety_mixer_.reset();

    last_perc_ = PercussionFeatures{};
    last_tonal_ = TonalFeatures{};
}

StereoSample TransducerEngine::process_sample(float x) noexcept {
    const float x_clean = std::isfinite(x) ? x : 0.0f;

    last_perc_ = perc_tracker_.process_sample(x_clean);
    if (last_perc_.triggered) {
        perc_synth_.trigger(last_perc_);
    }

    last_tonal_ = tonal_tracker_.process_sample(x_clean, last_perc_.suppress_tonal);

    const StereoSample perc_out = perc_synth_.process_sample();
    const StereoSample tonal_out = tonal_synth_.process_sample(last_tonal_);
    return safety_mixer_.process_sample(perc_out, tonal_out, x, cfg_.dry_mix);
}

void TransducerEngine::process_block(const float* mono_in, float* stereo_out, size_t frames) noexcept {
    if (stereo_out == nullptr || frames == 0) {
        return;
    }

    for (size_t i = 0; i < frames; ++i) {
        const float x = (mono_in != nullptr) ? mono_in[i] : 0.0f;
        const StereoSample s = process_sample(x);
        stereo_out[2 * i] = s.l;
        stereo_out[2 * i + 1] = s.r;
    }
}

}  // namespace vt
