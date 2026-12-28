// Coordinates the zero-allocation causal dual-path DSP graph per sample/block with live parameter smoothing and click-free bypass.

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
    cfg_.output_trim = std::isfinite(cfg.output_trim) ? clampf(cfg.output_trim, 0.01f, 16.0f) : 1.0f;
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

    param_alpha_ = 1.0f - std::exp(-1.0f / std::max(1.0f, 0.003f * cfg_.sample_rate));
    bypass_step_ = 1.0f / std::max(1.0f, 0.004f * cfg_.sample_rate);
    bypass_wet_gain_ = cfg_.bypass ? 0.0f : 1.0f;
    dry_mix_cur_ = cfg_.dry_mix;
    input_gain_cur_ = cfg_.input_gain;
    perc_level_cur_ = cfg_.perc_level;
    tonal_level_cur_ = cfg_.tonal_level;
    last_x_clean_ = 0.0f;
    input_peak_abs_ = 0.0f;

    perc_tracker_.configure(cfg_.sample_rate,
                            cfg_.wind_hpf_hz,
                            cfg_.perc_thresh_scale,
                            cfg_.kick_thresh_scale,
                            cfg_.snare_thresh_scale,
                            cfg_.hat_thresh_scale,
                            cfg_.perc_cooldown_ms);
    tonal_tracker_.configure(cfg_.sample_rate,
                             cfg_.min_f0_hz,
                             cfg_.max_f0_hz,
                             cfg_.tonal_enter_db,
                             cfg_.tonal_exit_db,
                             cfg_.wind_hpf_hz,
                             cfg_.voicing_d_prime_exit);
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
                           cfg_.drone_level,
                           cfg_.drone_ratio);
    safety_mixer_.set_output_trim(cfg_.output_trim);
    safety_mixer_.reset();

    last_perc_ = PercussionFeatures{};
    last_tonal_ = TonalFeatures{};
    metrics_view_ = SafetyMetrics{};
    metrics_view_.gate_gain = gate_gain_;
}

void TransducerEngine::reset() noexcept {
    perc_tracker_.reset();
    tonal_tracker_.reset();
    perc_synth_.reset();
    tonal_synth_.reset();
    safety_mixer_.reset();
    gate_env_ = 0.0f;
    gate_gain_ = (gate_lin_thresh_ > 0.0f) ? 0.0f : 1.0f;
    bypass_wet_gain_ = cfg_.bypass ? 0.0f : 1.0f;
    dry_mix_cur_ = cfg_.dry_mix;
    input_gain_cur_ = cfg_.input_gain;
    perc_level_cur_ = cfg_.perc_level;
    tonal_level_cur_ = cfg_.tonal_level;
    last_x_clean_ = 0.0f;
    input_peak_abs_ = 0.0f;

    last_perc_ = PercussionFeatures{};
    last_tonal_ = TonalFeatures{};
    metrics_view_ = SafetyMetrics{};
    metrics_view_.gate_gain = gate_gain_;
}

void TransducerEngine::set_dry_mix(float dry_mix) noexcept {
    cfg_.dry_mix = std::isfinite(dry_mix) ? clampf(dry_mix, 0.0f, 1.0f) : 0.0f;
}

void TransducerEngine::set_input_gain(float gain_lin) noexcept {
    cfg_.input_gain = std::isfinite(gain_lin) ? clampf(gain_lin, 0.01f, 64.0f) : 1.0f;
}

void TransducerEngine::set_output_trim(float trim_lin) noexcept {
    cfg_.output_trim = std::isfinite(trim_lin) ? clampf(trim_lin, 0.01f, 16.0f) : 1.0f;
    safety_mixer_.set_output_trim(cfg_.output_trim);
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

void TransducerEngine::set_voice(SynthVoice voice) noexcept {
    cfg_.voice = voice;
    tonal_synth_.set_voice(voice);
}

void TransducerEngine::set_formant_shift(float shift) noexcept {
    cfg_.formant_shift = std::isfinite(shift) ? clampf(shift, 0.5f, 2.0f) : 1.0f;
    tonal_synth_.set_formant_shift(cfg_.formant_shift);
}

void TransducerEngine::set_resonator_q_scale(float q_scale) noexcept {
    cfg_.resonator_q_scale = std::isfinite(q_scale) ? clampf(q_scale, 0.25f, 4.0f) : 1.0f;
    tonal_synth_.set_resonator_q_scale(cfg_.resonator_q_scale);
}

void TransducerEngine::set_breath_gain(float gain) noexcept {
    cfg_.breath_gain = std::isfinite(gain) ? clampf(gain, 0.0f, 2.0f) : 1.0f;
    tonal_synth_.set_breath_gain(cfg_.breath_gain);
}

void TransducerEngine::set_breath_bypass(bool bypass) noexcept {
    cfg_.breath_bypass = bypass;
    tonal_synth_.set_breath_bypass(bypass);
}

void TransducerEngine::set_drone(float drone_hz, float drone_level, float drone_ratio) noexcept {
    cfg_.drone_hz = (std::isfinite(drone_hz) && drone_hz >= 0.0f) ? drone_hz : 0.0f;
    cfg_.drone_level = std::isfinite(drone_level) ? clampf(drone_level, 0.0f, 1.0f) : 0.0f;
    cfg_.drone_ratio = std::isfinite(drone_ratio) ? clampf(drone_ratio, 1.0f, 2.0f) : 1.5f;
    tonal_synth_.set_drone(cfg_.drone_hz, cfg_.drone_level, cfg_.drone_ratio);
}

void TransducerEngine::set_drone_ratio(float drone_ratio) noexcept {
    cfg_.drone_ratio = std::isfinite(drone_ratio) ? clampf(drone_ratio, 1.0f, 2.0f) : 1.5f;
    tonal_synth_.set_drone(cfg_.drone_hz, cfg_.drone_level, cfg_.drone_ratio);
}

void TransducerEngine::set_noise_gate_db(float gate_db) noexcept {
    cfg_.noise_gate_db = std::isfinite(gate_db) ? gate_db : -96.0f;
    gate_lin_thresh_ = (std::isfinite(cfg_.noise_gate_db) && cfg_.noise_gate_db > -90.0f)
                           ? db_to_lin(clampf(cfg_.noise_gate_db, -90.0f, -6.0f))
                           : 0.0f;
    if (gate_lin_thresh_ <= 0.0f) {
        gate_gain_ = 1.0f;
    }
}

void TransducerEngine::set_wind_hpf_hz(float hpf_hz) noexcept {
    cfg_.wind_hpf_hz = std::isfinite(hpf_hz) ? clampf(hpf_hz, 5.0f, 300.0f) : 5.0f;
    perc_tracker_.set_wind_hpf_hz(cfg_.wind_hpf_hz);
    tonal_tracker_.set_wind_hpf_hz(cfg_.wind_hpf_hz);
}

void TransducerEngine::set_perc_thresh(float global_scale, float kick_scale, float snare_scale, float hat_scale) noexcept {
    cfg_.perc_thresh_scale = std::isfinite(global_scale) ? clampf(global_scale, 0.1f, 4.0f) : 1.0f;
    cfg_.kick_thresh_scale = std::isfinite(kick_scale) ? clampf(kick_scale, 0.25f, 4.0f) : 1.0f;
    cfg_.snare_thresh_scale = std::isfinite(snare_scale) ? clampf(snare_scale, 0.25f, 4.0f) : 1.0f;
    cfg_.hat_thresh_scale = std::isfinite(hat_scale) ? clampf(hat_scale, 0.25f, 4.0f) : 1.0f;
    perc_tracker_.set_thresh_scale(cfg_.perc_thresh_scale);
    perc_tracker_.set_band_thresh_scales(cfg_.kick_thresh_scale, cfg_.snare_thresh_scale, cfg_.hat_thresh_scale);
}

void TransducerEngine::set_perc_cooldown_ms(float cooldown_ms) noexcept {
    cfg_.perc_cooldown_ms = std::isfinite(cooldown_ms) ? clampf(cooldown_ms, 15.0f, 200.0f) : 35.0f;
    perc_tracker_.set_cooldown_ms(cfg_.perc_cooldown_ms);
}

void TransducerEngine::set_drum_tuning(float kick_hz, float kick_decay_ms,
                                       float snare_hz, float snare_decay_ms,
                                       float hat_decay_ms) noexcept {
    cfg_.kick_freq_hz = kick_hz;
    cfg_.kick_decay_ms = kick_decay_ms;
    cfg_.snare_freq_hz = snare_hz;
    cfg_.snare_decay_ms = snare_decay_ms;
    cfg_.hat_decay_ms = hat_decay_ms;
    perc_synth_.set_tuning(kick_hz, kick_decay_ms, snare_hz, snare_decay_ms, hat_decay_ms);
}

void TransducerEngine::set_tonal_thresholds_db(float enter_db, float exit_db) noexcept {
    cfg_.tonal_enter_db = enter_db;
    cfg_.tonal_exit_db = exit_db;
    tonal_tracker_.set_thresholds_db(enter_db, exit_db);
}

void TransducerEngine::set_voicing_d_prime_exit(float d_prime_exit) noexcept {
    cfg_.voicing_d_prime_exit = std::isfinite(d_prime_exit) ? clampf(d_prime_exit, 0.20f, 0.65f) : 0.30f;
    tonal_tracker_.set_voicing_d_prime_exit(cfg_.voicing_d_prime_exit);
}

void TransducerEngine::set_f0_range(float min_f0_hz, float max_f0_hz) noexcept {
    cfg_.min_f0_hz = std::isfinite(min_f0_hz) ? clampf(min_f0_hz, 30.0f, 200.0f) : 75.0f;
    cfg_.max_f0_hz = std::isfinite(max_f0_hz) ? clampf(max_f0_hz, std::max(200.0f, cfg_.min_f0_hz + 50.0f), 2000.0f) : 800.0f;
    tonal_tracker_.set_f0_range(cfg_.min_f0_hz, cfg_.max_f0_hz);
}

StereoSample TransducerEngine::process_sample_stems(float x, StemOutputs& stems) noexcept {
    // Smooth live mix/gain parameters to eliminate zipper clicks.
    input_gain_cur_ += param_alpha_ * (cfg_.input_gain - input_gain_cur_);
    dry_mix_cur_ += param_alpha_ * (cfg_.dry_mix - dry_mix_cur_);
    perc_level_cur_ += param_alpha_ * (cfg_.perc_level - perc_level_cur_);
    tonal_level_cur_ += param_alpha_ * (cfg_.tonal_level - tonal_level_cur_);
    flush_denormal(input_gain_cur_);
    flush_denormal(dry_mix_cur_);
    flush_denormal(perc_level_cur_);
    flush_denormal(tonal_level_cur_);

    const float bypass_target = cfg_.bypass ? 0.0f : 1.0f;
    if (bypass_wet_gain_ < bypass_target) {
        bypass_wet_gain_ = std::min(bypass_target, bypass_wet_gain_ + bypass_step_);
    } else if (bypass_wet_gain_ > bypass_target) {
        bypass_wet_gain_ = std::max(bypass_target, bypass_wet_gain_ - bypass_step_);
    }

    const float x_finite = std::isfinite(x) ? x : 0.0f;
    float x_clean = x_finite * input_gain_cur_;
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
    } else {
        gate_gain_ = 1.0f;
    }

    last_x_clean_ = x_clean;
    input_peak_abs_ = std::max(input_peak_abs_, std::abs(x_clean));

    const bool fully_bypassed = (cfg_.bypass && bypass_wet_gain_ <= 0.0f);
    if (fully_bypassed) {
        last_perc_ = PercussionFeatures{};
        last_tonal_ = TonalFeatures{};
        const float dry_lvl = (cfg_.bypass_mode == BypassMode::Dry) ? 1.0f : 0.0f;
        const StereoSample dry_s{x_clean * dry_lvl, x_clean * dry_lvl};
        const float dry_in = std::isfinite(x) ? x_clean : x;
        const StereoSample out = safety_mixer_.process_sample(StereoSample{}, StereoSample{}, dry_in, dry_lvl);
        metrics_view_ = safety_mixer_.metrics();
        metrics_view_.input_peak_abs = input_peak_abs_;
        metrics_view_.gate_gain = gate_gain_;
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
        const float pl = perc_level_cur_ * bypass_wet_gain_;
        kick_stem = StereoSample{perc_synth_.last_kick().l * pl, perc_synth_.last_kick().r * pl};
        snare_stem = StereoSample{perc_synth_.last_snare().l * pl, perc_synth_.last_snare().r * pl};
        hat_stem = StereoSample{perc_synth_.last_hat().l * pl, perc_synth_.last_hat().r * pl};
        perc_out.l *= pl;
        perc_out.r *= pl;
    }

    StereoSample tonal_out{};
    if (!cfg_.perc_only && !cfg_.tonal_mute) {
        tonal_out = tonal_synth_.process_sample(last_tonal_, false);
        const float tl = tonal_level_cur_ * bypass_wet_gain_;
        tonal_out.l *= tl;
        tonal_out.r *= tl;
    }
    // Keep reference drone independent of Mute T (and tonal_level) so practice drones stay audible.
    if (!cfg_.perc_only && cfg_.drone_hz > 0.0f && cfg_.drone_level > 0.0f) {
        const float drone_s = tonal_synth_.process_drone_sample() * bypass_wet_gain_;
        tonal_out.l += drone_s;
        tonal_out.r += drone_s;
    }

    const float eff_dry_mix = (cfg_.bypass_mode == BypassMode::Dry)
                                  ? (dry_mix_cur_ * bypass_wet_gain_ + (1.0f - bypass_wet_gain_))
                                  : (dry_mix_cur_ * bypass_wet_gain_);
    const float dry_for_mix = std::isfinite(x) ? x_clean : x;
    const StereoSample mix = safety_mixer_.process_sample(perc_out, tonal_out, dry_for_mix, eff_dry_mix);
    metrics_view_ = safety_mixer_.metrics();
    metrics_view_.input_peak_abs = input_peak_abs_;
    metrics_view_.gate_gain = gate_gain_;
    const StereoSample dry_stem{x_clean * eff_dry_mix, x_clean * eff_dry_mix};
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
