// Implements the extern "C" ABI wrapper over TransducerEngine and named presets for cross-language embedding.

#include "dsp/vt_c_api.h"
#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"

#include <new>

namespace {

vt::EngineConfig to_cpp(const vt_config_t& c) {
    vt::EngineConfig out{};
    out.sample_rate = c.sample_rate;
    out.dry_mix = c.dry_mix;
    out.input_gain = c.input_gain;
    out.noise_gate_db = c.noise_gate_db;
    out.wind_hpf_hz = c.wind_hpf_hz;
    out.tonal_enter_db = c.tonal_enter_db;
    out.tonal_exit_db = c.tonal_exit_db;
    out.perc_thresh_scale = c.perc_thresh_scale;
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
    return out;
}

vt_config_t from_cpp(const vt::EngineConfig& c) {
    vt_config_t out{};
    out.sample_rate = c.sample_rate;
    out.dry_mix = c.dry_mix;
    out.input_gain = c.input_gain;
    out.noise_gate_db = c.noise_gate_db;
    out.wind_hpf_hz = c.wind_hpf_hz;
    out.tonal_enter_db = c.tonal_enter_db;
    out.tonal_exit_db = c.tonal_exit_db;
    out.perc_thresh_scale = c.perc_thresh_scale;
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
    return out;
}

}  // namespace

struct vt_engine {
    vt::TransducerEngine impl;
};

extern "C" {

void vt_default_config(vt_config_t* cfg) {
    if (cfg != nullptr) {
        *cfg = from_cpp(vt::EngineConfig{});
    }
}

int vt_apply_preset(const char* name, vt_config_t* cfg) {
    if (name == nullptr || cfg == nullptr) {
        return 0;
    }
    vt::EngineConfig cpp = to_cpp(*cfg);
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
        eng->impl.configure(to_cpp(*cfg));
    }
    return eng;
}

void vt_destroy(vt_engine_t* engine) {
    delete engine;
}

void vt_configure(vt_engine_t* engine, const vt_config_t* cfg) {
    if (engine != nullptr && cfg != nullptr) {
        engine->impl.configure(to_cpp(*cfg));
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

void vt_process_block(vt_engine_t* engine, const float* mono_in, float* stereo_interleaved_out, size_t frames) {
    if (engine == nullptr) {
        return;
    }
    engine->impl.process_block(mono_in, stereo_interleaved_out, frames);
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
    out->voiced = t.voiced ? 1 : 0;
    out->f0_hz = t.f0_hz;
    out->f1_hz = t.f1_hz;
    out->f2_hz = t.f2_hz;
    out->env = t.env;
    out->noisiness = t.noisiness;
}

void vt_get_safety_metrics(const vt_engine_t* engine, vt_safety_metrics_t* out) {
    if (engine == nullptr || out == nullptr) {
        return;
    }
    const auto& m = engine->impl.safety_metrics();
    out->peak_abs = m.peak_abs;
    out->non_finite_count = m.non_finite_count;
    out->clipped_count = m.clipped_count;
}

}  // extern "C"
