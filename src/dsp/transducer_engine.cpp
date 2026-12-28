// Coordinates the zero-allocation causal dual-path DSP graph per sample/block, passing percussion suppression into the tonal tracker.

#include "dsp/transducer_engine.hpp"

#include <algorithm>
#include <cmath>

namespace vt {

TransducerEngine::TransducerEngine() noexcept {
    configure(EngineConfig{});
}

void TransducerEngine::configure(const EngineConfig& cfg) noexcept {
    cfg_ = cfg;
    cfg_.sample_rate = std::isfinite(cfg.sample_rate)
                           ? clampf(cfg.sample_rate, kMinSampleRate, kMaxSampleRate)
                           : kDefaultSampleRate;
    cfg_.dry_mix = std::isfinite(cfg.dry_mix) ? clampf(cfg.dry_mix, 0.0f, 1.0f) : 0.0f;
    cfg_.input_gain = std::isfinite(cfg.input_gain) ? clampf(cfg.input_gain, 0.01f, 64.0f) : 1.0f;
    cfg_.perc_level = std::isfinite(cfg.perc_level) ? clampf(cfg.perc_level, 0.0f, 2.0f) : 1.0f;
    cfg_.tonal_level = std::isfinite(cfg.tonal_level) ? clampf(cfg.tonal_level, 0.0f, 2.0f) : 1.0f;
    cfg_.sub_level = std::isfinite(cfg.sub_level) ? clampf(cfg.sub_level, 0.0f, 2.0f) : 0.25f;

    gate_lin_thresh_ = (std::isfinite(cfg_.noise_gate_db) && cfg_.noise_gate_db > -90.0f)
                           ? db_to_lin(clampf(cfg_.noise_gate_db, -90.0f, -6.0f))
                           : 0.0f;
    gate_attack_ = 1.0f - std::exp(-1.0f / std::max(1.0f, 0.002f * cfg_.sample_rate));
    gate_release_ = 1.0f - std::exp(-1.0f / std::max(1.0f, 0.040f * cfg_.sample_rate));
    gate_env_ = 0.0f;
    gate_gain_ = (gate_lin_thresh_ > 0.0f) ? 0.0f : 1.0f;

    perc_tracker_.configure(cfg_.sample_rate, cfg_.wind_hpf_hz, cfg_.perc_thresh_scale);
    tonal_tracker_.configure(cfg_.sample_rate,
                             cfg_.min_f0_hz,
                             cfg_.max_f0_hz,
                             cfg_.tonal_enter_db,
                             cfg_.tonal_exit_db,
                             cfg_.wind_hpf_hz);
    perc_synth_.configure(cfg_.sample_rate,
                          cfg_.kick_freq_hz,
                          cfg_.kick_decay_ms,
                          cfg_.snare_freq_hz,
                          cfg_.snare_decay_ms,
                          cfg_.hat_decay_ms);
    tonal_synth_.configure(cfg_.sample_rate,
                           cfg_.voice,
                           cfg_.formant_shift,
                           cfg_.resonator_q_scale,
                           cfg_.breath_gain,
                           cfg_.breath_bypass,
                           cfg_.sub_level,
                           cfg_.drone_hz,
                           cfg_.drone_level);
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
    gate_env_ = 0.0f;
    gate_gain_ = (gate_lin_thresh_ > 0.0f) ? 0.0f : 1.0f;

    last_perc_ = PercussionFeatures{};
    last_tonal_ = TonalFeatures{};
}

void TransducerEngine::set_dry_mix(float dry_mix) noexcept {
    cfg_.dry_mix = std::isfinite(dry_mix) ? clampf(dry_mix, 0.0f, 1.0f) : 0.0f;
}

void TransducerEngine::set_input_gain(float gain_lin) noexcept {
    cfg_.input_gain = std::isfinite(gain_lin) ? clampf(gain_lin, 0.01f, 64.0f) : 1.0f;
}

void TransducerEngine::set_perc_level(float level) noexcept {
    cfg_.perc_level = std::isfinite(level) ? clampf(level, 0.0f, 2.0f) : 1.0f;
}

void TransducerEngine::set_tonal_level(float level) noexcept {
    cfg_.tonal_level = std::isfinite(level) ? clampf(level, 0.0f, 2.0f) : 1.0f;
}

void TransducerEngine::set_sub_level(float level) noexcept {
    cfg_.sub_level = std::isfinite(level) ? clampf(level, 0.0f, 2.0f) : 0.25f;
    tonal_synth_.set_sub_level(cfg_.sub_level);
}

StereoSample TransducerEngine::process_sample_stems(float x, StemOutputs& stems) noexcept {
    const float x_finite = std::isfinite(x) ? x : 0.0f;
    float x_clean = x_finite * cfg_.input_gain;
    if (!std::isfinite(x_clean)) {
        x_clean = 0.0f;
    }

    if (gate_lin_thresh_ > 0.0f) {
        const float abs_x = std::abs(x_clean);
        const float env_alpha = (abs_x > gate_env_) ? gate_attack_ : gate_release_;
        gate_env_ += env_alpha * (abs_x - gate_env_);
        flush_denormal(gate_env_);
        const float target_g = (gate_env_ >= gate_lin_thresh_) ? 1.0f : 0.0f;
        const float g_alpha = (target_g > gate_gain_) ? gate_attack_ : gate_release_;
        gate_gain_ += g_alpha * (target_g - gate_gain_);
        flush_denormal(gate_gain_);
        x_clean *= gate_gain_;
    }

    if (cfg_.bypass) {
        last_perc_ = PercussionFeatures{};
        last_tonal_ = TonalFeatures{};
        const StereoSample dry_s{x_finite, x_finite};
        const StereoSample out = safety_mixer_.process_sample(StereoSample{}, StereoSample{}, x, 1.0f);
        stems = StemOutputs{StereoSample{}, StereoSample{}, StereoSample{}, StereoSample{}, dry_s, out};
        return out;
    }

    if (cfg_.tonal_only) {
        last_perc_ = PercussionFeatures{};
    } else {
        last_perc_ = perc_tracker_.process_sample(x_clean);
        if (last_perc_.triggered && !cfg_.perc_mute) {
            perc_synth_.trigger(last_perc_);
        }
    }

    const bool suppress = (!cfg_.tonal_only && !cfg_.allow_overlap) ? last_perc_.suppress_tonal : false;
    if (cfg_.perc_only) {
        last_tonal_ = TonalFeatures{};
    } else {
        last_tonal_ = tonal_tracker_.process_sample(x_clean, suppress);
    }

    StereoSample perc_out{};
    StereoSample kick_stem{};
    StereoSample snare_stem{};
    StereoSample hat_stem{};
    if (!cfg_.tonal_only && !cfg_.perc_mute) {
        perc_out = perc_synth_.process_sample();
        const float pl = cfg_.perc_level;
        kick_stem = StereoSample{perc_synth_.last_kick().l * pl, perc_synth_.last_kick().r * pl};
        snare_stem = StereoSample{perc_synth_.last_snare().l * pl, perc_synth_.last_snare().r * pl};
        hat_stem = StereoSample{perc_synth_.last_hat().l * pl, perc_synth_.last_hat().r * pl};
        perc_out.l *= pl;
        perc_out.r *= pl;
    }

    StereoSample tonal_out{};
    if (!cfg_.perc_only && !cfg_.tonal_mute) {
        tonal_out = tonal_synth_.process_sample(last_tonal_);
        tonal_out.l *= cfg_.tonal_level;
        tonal_out.r *= cfg_.tonal_level;
    }

    const StereoSample mix = safety_mixer_.process_sample(perc_out, tonal_out, x, cfg_.dry_mix);
    const StereoSample dry_stem{x_finite * cfg_.dry_mix, x_finite * cfg_.dry_mix};
    stems = StemOutputs{kick_stem, snare_stem, hat_stem, tonal_out, dry_stem, mix};
    return mix;
}

StereoSample TransducerEngine::process_sample(float x) noexcept {
    StemOutputs stems{};
    return process_sample_stems(x, stems);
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
