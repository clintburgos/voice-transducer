// Implements the versioned extern "C" ABI wrapper over TransducerEngine and named presets for cross-language embedding.

#include "dsp/vt_c_api.h"
#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"

#include <algorithm>
#include <cstring>
#include <new>

namespace {

vt_config_t from_cpp(const vt::EngineConfig& c) {
    vt_config_t out{};
    out.struct_size = static_cast<uint32_t>(sizeof(vt_config_t));
    out.sample_rate = c.sample_rate;
    out.dry_mix = c.dry_mix;
    out.input_gain = c.input_gain;
    out.output_trim = c.output_trim;
    out.noise_gate_db = c.noise_gate_db;
    out.wind_hpf_hz = c.wind_hpf_hz;
    out.tonal_enter_db = c.tonal_enter_db;
    out.tonal_exit_db = c.tonal_exit_db;
    out.perc_thresh_scale = c.perc_thresh_scale;
    out.kick_thresh_scale = c.kick_thresh_scale;
    out.snare_thresh_scale = c.snare_thresh_scale;
    out.hat_thresh_scale = c.hat_thresh_scale;
    out.perc_cooldown_ms = c.perc_cooldown_ms;
    out.voicing_d_prime_exit = c.voicing_d_prime_exit;
    out.tonal_only = c.tonal_only ? 1 : 0;
    out.perc_only = c.perc_only ? 1 : 0;
    out.allow_overlap = c.allow_overlap ? 1 : 0;
    out.breath_bypass = c.breath_bypass ? 1 : 0;
    out.min_f0_hz = c.min_f0_hz;
    out.max_f0_hz = c.max_f0_hz;
    out.voice_id = static_cast<int>(c.voice);
    out.formant_shift = c.formant_shift;
    out.resonator_q_scale = c.resonator_q_scale;
    out.breath_gain = c.breath_gain;
    out.sub_level = c.sub_level;
    out.drone_hz = c.drone_hz;
    out.drone_level = c.drone_level;
    out.kick_freq_hz = c.kick_freq_hz;
    out.kick_decay_ms = c.kick_decay_ms;
    out.snare_freq_hz = c.snare_freq_hz;
    out.snare_decay_ms = c.snare_decay_ms;
    out.hat_decay_ms = c.hat_decay_ms;
    out.perc_level = c.perc_level;
    out.tonal_level = c.tonal_level;
    out.bypass = c.bypass ? 1 : 0;
    out.bypass_mode = static_cast<int>(c.bypass_mode);
    out.perc_mute = c.perc_mute ? 1 : 0;
    out.tonal_mute = c.tonal_mute ? 1 : 0;
    out.drone_ratio = c.drone_ratio;
    return out;
}

vt::EngineConfig to_cpp(const vt_config_t* src) {
    vt_config_t c = from_cpp(vt::EngineConfig{});
    if (src != nullptr) {
        const size_t copy_bytes = (src->struct_size >= sizeof(uint32_t))
                                      ? std::min(static_cast<size_t>(src->struct_size), sizeof(vt_config_t))
                                      : sizeof(vt_config_t);
        std::memcpy(&c, src, copy_bytes);
        c.struct_size = static_cast<uint32_t>(sizeof(vt_config_t));
    }

    vt::EngineConfig out{};
    out.sample_rate = c.sample_rate;
    out.dry_mix = c.dry_mix;
    out.input_gain = c.input_gain;
    out.output_trim = c.output_trim;
    out.noise_gate_db = c.noise_gate_db;
    out.wind_hpf_hz = c.wind_hpf_hz;
    out.tonal_enter_db = c.tonal_enter_db;
    out.tonal_exit_db = c.tonal_exit_db;
    out.perc_thresh_scale = c.perc_thresh_scale;
    out.kick_thresh_scale = c.kick_thresh_scale;
    out.snare_thresh_scale = c.snare_thresh_scale;
    out.hat_thresh_scale = c.hat_thresh_scale;
    out.perc_cooldown_ms = c.perc_cooldown_ms;
    out.voicing_d_prime_exit = c.voicing_d_prime_exit;
    out.tonal_only = (c.tonal_only != 0);
    out.perc_only = (c.perc_only != 0);
    out.allow_overlap = (c.allow_overlap != 0);
    out.breath_bypass = (c.breath_bypass != 0);
    out.min_f0_hz = c.min_f0_hz;
    out.max_f0_hz = c.max_f0_hz;
    out.voice = static_cast<vt::SynthVoice>(vt::clampf(static_cast<float>(c.voice_id), 0.0f, 4.0f));
    out.formant_shift = c.formant_shift;
    out.resonator_q_scale = c.resonator_q_scale;
    out.breath_gain = c.breath_gain;
    out.sub_level = c.sub_level;
    out.drone_hz = c.drone_hz;
    out.drone_level = c.drone_level;
    out.kick_freq_hz = c.kick_freq_hz;
    out.kick_decay_ms = c.kick_decay_ms;
    out.snare_freq_hz = c.snare_freq_hz;
    out.snare_decay_ms = c.snare_decay_ms;
    out.hat_decay_ms = c.hat_decay_ms;
    out.perc_level = c.perc_level;
    out.tonal_level = c.tonal_level;
    out.bypass = (c.bypass != 0);
    out.bypass_mode = (c.bypass_mode == 1) ? vt::BypassMode::MuteWet : vt::BypassMode::Dry;
    out.perc_mute = (c.perc_mute != 0);
    out.tonal_mute = (c.tonal_mute != 0);
    out.drone_ratio = c.drone_ratio;
    return out;
}

}  // namespace

struct vt_engine {
    vt::TransducerEngine impl;
};

extern "C" {

const char* vt_version(void) {
    return VT_VERSION_STRING;
}

int vt_api_version(void) {
    return VT_API_VERSION;
}

size_t vt_preset_count(void) {
    return vt::list_preset_infos().size();
}

const char* vt_preset_name(size_t index) {
    const auto& infos = vt::list_preset_infos();
    return (index < infos.size()) ? infos[index].name : nullptr;
}

const char* vt_preset_description(size_t index) {
    const auto& infos = vt::list_preset_infos();
    return (index < infos.size()) ? infos[index].description : nullptr;
}

void vt_default_config(vt_config_t* cfg) {
    if (cfg != nullptr) {
        *cfg = from_cpp(vt::EngineConfig{});
    }
}

int vt_apply_preset(const char* name, vt_config_t* cfg) {
    if (name == nullptr || cfg == nullptr) {
        return 0;
    }
    vt::EngineConfig cpp = to_cpp(cfg);
    if (!vt::apply_preset(name, cpp)) {
        return 0;
    }
    *cfg = from_cpp(cpp);
    return 1;
}

vt_engine_t* vt_create(const vt_config_t* cfg) {
    auto* eng = new (std::nothrow) vt_engine{};
    if (eng == nullptr) {
        return nullptr;
    }
    if (cfg != nullptr) {
        eng->impl.configure(to_cpp(cfg));
    }
    return eng;
}

void vt_destroy(vt_engine_t* engine) {
    delete engine;
}

void vt_configure(vt_engine_t* engine, const vt_config_t* cfg) {
    if (engine != nullptr && cfg != nullptr) {
        engine->impl.configure(to_cpp(cfg));
    }
}

void vt_reset(vt_engine_t* engine) {
    if (engine != nullptr) {
        engine->impl.reset();
    }
}

void vt_process_sample(vt_engine_t* engine, float mono_in, float* out_l, float* out_r) {
    if (engine == nullptr) {
        return;
    }
    const vt::StereoSample s = engine->impl.process_sample(mono_in);
    if (out_l != nullptr) {
        *out_l = s.l;
    }
    if (out_r != nullptr) {
        *out_r = s.r;
    }
}

void vt_process_sample_stems(vt_engine_t* engine, float mono_in, vt_stems_t* stems) {
    if (engine == nullptr) {
        return;
    }
    vt::StemOutputs st{};
    (void)engine->impl.process_sample_stems(mono_in, st);
    if (stems != nullptr) {
        stems->kick_l = st.kick.l;
        stems->kick_r = st.kick.r;
        stems->snare_l = st.snare.l;
        stems->snare_r = st.snare.r;
        stems->hat_l = st.hat.l;
        stems->hat_r = st.hat.r;
        stems->tonal_l = st.tonal.l;
        stems->tonal_r = st.tonal.r;
        stems->dry_l = st.dry.l;
        stems->dry_r = st.dry.r;
        stems->mix_l = st.mix.l;
        stems->mix_r = st.mix.r;
    }
}

void vt_process_block_stems(vt_engine_t* engine, const float* mono_in, vt_stems_t* stems_out, size_t frames) {
    if (engine == nullptr || stems_out == nullptr || frames == 0) {
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        const float x = (mono_in != nullptr) ? mono_in[i] : 0.0f;
        vt_process_sample_stems(engine, x, &stems_out[i]);
    }
}

void vt_process_block(vt_engine_t* engine, const float* mono_in, float* stereo_interleaved_out, size_t frames) {
    if (engine == nullptr) {
        return;
    }
    engine->impl.process_block(mono_in, stereo_interleaved_out, frames);
}

void vt_set_bypass(vt_engine_t* engine, int bypass) {
    if (engine != nullptr) engine->impl.set_bypass(bypass != 0);
}

void vt_set_bypass_mode(vt_engine_t* engine, int mode) {
    if (engine != nullptr) {
        engine->impl.set_bypass_mode(mode == 1 ? vt::BypassMode::MuteWet : vt::BypassMode::Dry);
    }
}

void vt_set_perc_mute(vt_engine_t* engine, int mute) {
    if (engine != nullptr) engine->impl.set_perc_mute(mute != 0);
}

void vt_set_tonal_mute(vt_engine_t* engine, int mute) {
    if (engine != nullptr) engine->impl.set_tonal_mute(mute != 0);
}

void vt_set_dry_mix(vt_engine_t* engine, float dry_mix) {
    if (engine != nullptr) engine->impl.set_dry_mix(dry_mix);
}

void vt_set_input_gain(vt_engine_t* engine, float gain_lin) {
    if (engine != nullptr) engine->impl.set_input_gain(gain_lin);
}

void vt_set_output_trim(vt_engine_t* engine, float trim_lin) {
    if (engine != nullptr) engine->impl.set_output_trim(trim_lin);
}

void vt_set_perc_level(vt_engine_t* engine, float level) {
    if (engine != nullptr) engine->impl.set_perc_level(level);
}

void vt_set_tonal_level(vt_engine_t* engine, float level) {
    if (engine != nullptr) engine->impl.set_tonal_level(level);
}

void vt_set_sub_level(vt_engine_t* engine, float level) {
    if (engine != nullptr) engine->impl.set_sub_level(level);
}

void vt_set_voice(vt_engine_t* engine, int voice_id) {
    if (engine != nullptr) {
        engine->impl.set_voice(static_cast<vt::SynthVoice>(vt::clampf(static_cast<float>(voice_id), 0.0f, 4.0f)));
    }
}

void vt_set_formant_shift(vt_engine_t* engine, float ratio) {
    if (engine != nullptr) engine->impl.set_formant_shift(ratio);
}

void vt_set_resonator_q_scale(vt_engine_t* engine, float q_scale) {
    if (engine != nullptr) engine->impl.set_resonator_q_scale(q_scale);
}

void vt_set_breath_bypass(vt_engine_t* engine, int enabled) {
    if (engine != nullptr) engine->impl.set_breath_bypass(enabled != 0);
}

void vt_set_drone(vt_engine_t* engine, float drone_hz, float drone_level) {
    if (engine != nullptr) {
        const float ratio = engine->impl.config().drone_ratio;
        engine->impl.set_drone(drone_hz, drone_level, ratio);
    }
}

void vt_set_drone_ratio(vt_engine_t* engine, float drone_ratio) {
    if (engine != nullptr) {
        engine->impl.set_drone_ratio(drone_ratio);
    }
}

void vt_set_perc_thresh(vt_engine_t* engine, float global_scale, float kick_scale, float snare_scale, float hat_scale) {
    if (engine != nullptr) engine->impl.set_perc_thresh(global_scale, kick_scale, snare_scale, hat_scale);
}

void vt_set_drum_tuning(vt_engine_t* engine, float kick_hz, float kick_decay_ms, float snare_hz, float snare_decay_ms, float hat_decay_ms) {
    if (engine != nullptr) engine->impl.set_drum_tuning(kick_hz, kick_decay_ms, snare_hz, snare_decay_ms, hat_decay_ms);
}

void vt_get_last_features(const vt_engine_t* engine, vt_features_t* out) {
    if (engine == nullptr || out == nullptr) {
        return;
    }
    const auto& p = engine->impl.last_percussion();
    const auto& t = engine->impl.last_tonal();
    out->perc_triggered = p.triggered ? 1 : 0;
    out->drum_class = static_cast<int>(p.drum);
    out->perc_velocity = p.velocity;
    out->suppress_tonal = p.suppress_tonal ? 1 : 0;
    out->voiced = t.voiced ? 1 : 0;
    out->new_onset = t.new_onset ? 1 : 0;
    out->f0_hz = t.f0_hz;
    out->f1_hz = t.f1_hz;
    out->f2_hz = t.f2_hz;
    out->env = t.env;
    out->accent = t.accent;
    out->noisiness = t.noisiness;
}

void vt_get_safety_metrics(const vt_engine_t* engine, vt_safety_metrics_t* out) {
    if (engine == nullptr || out == nullptr) {
        return;
    }
    const auto& m = engine->impl.safety_metrics();
    out->peak_abs = m.peak_abs;
    out->input_peak_abs = m.input_peak_abs;
    out->max_gr_db = m.max_gr_db;
    out->gate_gain = m.gate_gain;
    out->non_finite_count = m.non_finite_count;
    out->clipped_count = m.clipped_count;
}

}  // extern "C"
