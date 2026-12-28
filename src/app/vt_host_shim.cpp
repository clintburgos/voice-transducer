// Implements the thin C bridge over AuhalEngine, CoreAudio device registry, presets, and WAV recording for the SwiftUI app.

#include "app/vt_host_shim.h"
#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"
#include "dsp/presets.hpp"
#include "dsp/wav_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

struct vt_host {
    vt::AuhalEngine engine;
    vt::WavStreamWriter recorder;
    std::mutex rec_mu;
    std::vector<vt::StereoSample> rec_buf{4096};
    vt::EngineConfig active_cfg{};
    std::atomic<bool> recording{false};
};

namespace {

void copy_err(char* buf, size_t cap, const std::string& msg) {
    if (buf == nullptr || cap == 0) return;
    const size_t n = std::min(cap - 1, msg.size());
    std::memcpy(buf, msg.data(), n);
    buf[n] = '\0';
}

const vt::AudioDeviceInfo* find_by_id(const std::vector<vt::AudioDeviceInfo>& devs, uint32_t id) {
    for (const auto& d : devs) {
        if (d.id == id) return &d;
    }
    return nullptr;
}

}  // namespace

extern "C" {

vt_host_t* vt_host_create(void) {
    return new (std::nothrow) vt_host{};
}

void vt_host_destroy(vt_host_t* host) {
    if (host == nullptr) return;
    vt_host_stop(host);
    delete host;
}

size_t vt_host_list_devices(vt_device_info_t* out, size_t max_count) {
    const auto devs = vt::enumerate_devices();
    if (out == nullptr || max_count == 0) return devs.size();
    const size_t n = std::min(devs.size(), max_count);
    for (size_t i = 0; i < n; ++i) {
        vt_device_info_t item{};
        item.id = devs[i].id;
        std::strncpy(item.name, devs[i].name.c_str(), sizeof(item.name) - 1);
        item.input_channels = devs[i].input_channels;
        item.output_channels = devs[i].output_channels;
        item.nominal_sr = devs[i].nominal_sample_rate;
        item.is_default_input = devs[i].is_default_input ? 1 : 0;
        item.is_default_output = devs[i].is_default_output ? 1 : 0;
        item.is_bluetooth = devs[i].is_bluetooth ? 1 : 0;
        item.is_built_in_speakers = devs[i].is_built_in_speakers ? 1 : 0;
        item.is_built_in_mic = devs[i].is_built_in_mic ? 1 : 0;
        out[i] = item;
    }
    return n;
}

size_t vt_host_preset_count(void) {
    return vt::list_preset_infos().size();
}

const char* vt_host_preset_name(size_t index) {
    const auto& infos = vt::list_preset_infos();
    return (index < infos.size()) ? infos[index].name : "";
}

const char* vt_host_preset_desc(size_t index) {
    const auto& infos = vt::list_preset_infos();
    return (index < infos.size()) ? infos[index].description : "";
}

int vt_host_start(vt_host_t* host, const vt_host_start_opts_t* opts, char* err_buf, size_t err_cap) {
    if (host == nullptr || opts == nullptr) {
        copy_err(err_buf, err_cap, "Invalid host arguments");
        return 0;
    }
    const auto devs = vt::enumerate_devices();
    const auto* in_dev = find_by_id(devs, opts->in_device_id);
    if (in_dev == nullptr || in_dev->input_channels == 0) {
        copy_err(err_buf, err_cap, "Selected input device is unavailable");
        return 0;
    }

    const vt::AudioDeviceInfo* out_dev = find_by_id(devs, opts->out_device_id);
    if (!opts->no_primary_out) {
        if (out_dev == nullptr || out_dev->output_channels == 0) {
            copy_err(err_buf, err_cap, "Selected output device is unavailable");
            return 0;
        }
        if (opts->require_headphones && out_dev->is_built_in_speakers) {
            copy_err(err_buf, err_cap, "Speaker Safety Guard: plug in wired headphones or disable 'Require Headphones'.");
            return 0;
        }
    }

    std::optional<vt::AudioDeviceInfo> aux_dev;
    if (opts->aux_device_id != 0) {
        const auto* a = find_by_id(devs, opts->aux_device_id);
        if (a != nullptr && a->output_channels > 0) aux_dev = *a;
    }

    if (opts->preset_name != nullptr && opts->preset_name[0] != '\0') {
        vt::apply_preset(opts->preset_name, host->active_cfg);
    }

    vt::AuhalConfig cfg{};
    cfg.input_device = *in_dev;
    if (out_dev != nullptr) cfg.output_device = *out_dev;
    cfg.aux_output_device = aux_dev;
    cfg.no_primary_out = (opts->no_primary_out != 0);
    cfg.in_channel_1based = opts->in_channel_1based;
    cfg.buffer_frames = (opts->buffer_frames >= 32 && opts->buffer_frames <= 512) ? opts->buffer_frames : 64;
    cfg.follow_clock = (opts->sample_rate <= 0.0);
    cfg.sample_rate = (opts->sample_rate > 0.0) ? opts->sample_rate : 48000.0;
    cfg.stems_mode = (opts->stems_mode != 0);
    cfg.dry_mix = host->active_cfg.dry_mix;
    cfg.dsp_config = host->active_cfg;
    cfg.enable_record_ring = true;

    std::string err;
    if (!host->engine.start(cfg, err)) {
        copy_err(err_buf, err_cap, err);
        return 0;
    }

    if (opts->record_wav_path != nullptr && opts->record_wav_path[0] != '\0') {
        vt_host_start_recording(host, opts->record_wav_path, err_buf, err_cap);
    }
    return 1;
}

void vt_host_stop(vt_host_t* host) {
    if (host == nullptr) return;
    host->engine.stop();
    vt_host_poll(host);
    vt_host_stop_recording(host);
}

void vt_host_poll(vt_host_t* host) {
    if (host == nullptr) return;
    std::lock_guard<std::mutex> lk(host->rec_mu);
    size_t n = host->engine.drain_record_samples(host->rec_buf.data(), host->rec_buf.size());
    while (n > 0) {
        if (host->recorder.is_open()) {
            host->recorder.append(host->rec_buf.data(), n);
        }
        n = host->engine.drain_record_samples(host->rec_buf.data(), host->rec_buf.size());
    }
}

void vt_host_get_stats(const vt_host_t* host, vt_host_stats_t* out) {
    if (host == nullptr || out == nullptr) return;
    const auto st = host->engine.snapshot_stats();
    out->running = host->engine.is_running() ? 1 : 0;
    out->device_lost = host->engine.device_lost() ? 1 : 0;
    out->clock_mismatch = st.clock_mismatch ? 1 : 0;
    out->in_db = vt::lin_to_db(st.in_clean_rms);
    out->in_peak_db = vt::lin_to_db(st.in_clean_peak_abs);
    out->out_db = vt::lin_to_db(st.out_rms);
    out->gr_db = st.gr_db;
    out->gate_gain = st.gate_gain;
    out->f0_hz = st.last_f0_hz;
    out->f1_hz = st.last_f1_hz;
    out->f2_hz = st.last_f2_hz;
    out->voiced = st.last_voiced ? 1 : 0;
    out->kick_count = st.kick_count;
    out->snare_count = st.snare_count;
    out->hat_count = st.hat_count;
    out->recorded_frames = host->recorder.frames_written();
    out->engine_sr = st.engine_sr;
    out->actual_frames = st.actual_in_frames;
}

int vt_host_start_recording(vt_host_t* host, const char* path, char* err_buf, size_t err_cap) {
    if (host == nullptr || path == nullptr || path[0] == '\0') return 0;
    std::lock_guard<std::mutex> lk(host->rec_mu);
    std::string err;
    const uint32_t sr = static_cast<uint32_t>(std::lround(host->engine.snapshot_stats().engine_sr));
    if (!host->recorder.open(path, sr > 0 ? sr : 48000u, err)) {
        copy_err(err_buf, err_cap, err);
        return 0;
    }
    host->recording.store(true, std::memory_order_release);
    return 1;
}

void vt_host_stop_recording(vt_host_t* host) {
    if (host == nullptr) return;
    std::lock_guard<std::mutex> lk(host->rec_mu);
    host->recorder.close();
    host->recording.store(false, std::memory_order_release);
}

int vt_host_is_recording(const vt_host_t* host) {
    return (host != nullptr && host->recording.load(std::memory_order_acquire)) ? 1 : 0;
}

void vt_host_apply_preset(vt_host_t* host, const char* name) {
    if (host == nullptr || name == nullptr) return;
    if (vt::apply_preset(name, host->active_cfg)) {
        host->engine.apply_preset_config_rt(host->active_cfg);
    }
}

void vt_host_get_active_config(const vt_host_t* host, vt_host_config_t* out) {
    if (host == nullptr || out == nullptr) return;
    const auto& c = host->active_cfg;
    out->voice_id = static_cast<int>(c.voice);
    out->bypass = c.bypass ? 1 : 0;
    out->bypass_mode = (c.bypass_mode == vt::BypassMode::MuteWet) ? 1 : 0;
    out->perc_mute = c.perc_mute ? 1 : 0;
    out->tonal_mute = c.tonal_mute ? 1 : 0;
    out->breath_bypass = c.breath_bypass ? 1 : 0;
    out->allow_overlap = c.allow_overlap ? 1 : 0;
    out->input_gain_db = vt::lin_to_db(std::max(c.input_gain, 1e-4f));
    out->dry_mix = c.dry_mix;
    out->sub_level = c.sub_level;
    out->perc_level = c.perc_level;
    out->tonal_level = c.tonal_level;
    out->perc_thresh = c.perc_thresh_scale;
    out->tonal_thresh_db = c.tonal_enter_db;
    out->formant_shift_st = 12.0f * std::log2(std::max(0.5f, c.formant_shift));
    out->resonator_q = c.resonator_q_scale;
    out->drone_hz = c.drone_hz;
    out->drone_level = c.drone_level;
}

void vt_host_set_voice(vt_host_t* host, int voice_id) {
    if (host == nullptr) return;
    const auto v = static_cast<vt::SynthVoice>(vt::clampf(static_cast<float>(voice_id), 0.0f, 4.0f));
    host->active_cfg.voice = v;
    host->engine.set_voice(v);
}

void vt_host_set_bypass(vt_host_t* host, int bypass) {
    if (host == nullptr) return;
    host->active_cfg.bypass = (bypass != 0);
    host->engine.set_bypass(bypass != 0);
}

void vt_host_set_bypass_mode(vt_host_t* host, int mode) {
    if (host == nullptr) return;
    const auto m = (mode == 1) ? vt::BypassMode::MuteWet : vt::BypassMode::Dry;
    host->active_cfg.bypass_mode = m;
    host->engine.set_bypass_mode(m);
}

void vt_host_set_perc_mute(vt_host_t* host, int mute) {
    if (host == nullptr) return;
    host->active_cfg.perc_mute = (mute != 0);
    host->engine.set_perc_mute(mute != 0);
}

void vt_host_set_tonal_mute(vt_host_t* host, int mute) {
    if (host == nullptr) return;
    host->active_cfg.tonal_mute = (mute != 0);
    host->engine.set_tonal_mute(mute != 0);
}

void vt_host_set_breath_bypass(vt_host_t* host, int on) {
    if (host == nullptr) return;
    host->active_cfg.breath_bypass = (on != 0);
    host->engine.set_breath_bypass(on != 0);
}

void vt_host_set_allow_overlap(vt_host_t* host, int on) {
    if (host == nullptr) return;
    host->active_cfg.allow_overlap = (on != 0);
    host->engine.set_allow_overlap(on != 0);
}

void vt_host_set_input_gain_db(vt_host_t* host, float db) {
    if (host == nullptr) return;
    const float lin = vt::db_to_lin(vt::clampf(db, -24.0f, 36.0f));
    host->active_cfg.input_gain = lin;
    host->engine.set_input_gain(lin);
}

void vt_host_set_dry_mix(vt_host_t* host, float mix) {
    if (host == nullptr) return;
    host->active_cfg.dry_mix = vt::clampf(mix, 0.0f, 1.0f);
    host->engine.set_dry_mix(host->active_cfg.dry_mix);
}

void vt_host_set_sub_level(vt_host_t* host, float level) {
    if (host == nullptr) return;
    host->active_cfg.sub_level = vt::clampf(level, 0.0f, 2.0f);
    host->engine.set_sub_level(host->active_cfg.sub_level);
}

void vt_host_set_perc_level(vt_host_t* host, float level) {
    if (host == nullptr) return;
    host->active_cfg.perc_level = vt::clampf(level, 0.0f, 2.0f);
    host->engine.set_perc_level(host->active_cfg.perc_level);
}

void vt_host_set_tonal_level(vt_host_t* host, float level) {
    if (host == nullptr) return;
    host->active_cfg.tonal_level = vt::clampf(level, 0.0f, 2.0f);
    host->engine.set_tonal_level(host->active_cfg.tonal_level);
}

void vt_host_set_perc_thresh(vt_host_t* host, float scale) {
    if (host == nullptr) return;
    host->active_cfg.perc_thresh_scale = vt::clampf(scale, 0.1f, 4.0f);
    host->engine.set_perc_thresh(host->active_cfg.perc_thresh_scale,
                                 host->active_cfg.kick_thresh_scale,
                                 host->active_cfg.snare_thresh_scale,
                                 host->active_cfg.hat_thresh_scale,
                                 host->active_cfg.perc_cooldown_ms);
}

void vt_host_set_tonal_thresh_db(vt_host_t* host, float enter_db) {
    if (host == nullptr) return;
    host->active_cfg.tonal_enter_db = vt::clampf(enter_db, -80.0f, -10.0f);
    host->active_cfg.tonal_exit_db = host->active_cfg.tonal_enter_db - 4.0f;
    host->engine.set_tonal_thresholds_db(host->active_cfg.tonal_enter_db,
                                         host->active_cfg.tonal_exit_db,
                                         host->active_cfg.voicing_d_prime_exit);
}

void vt_host_set_formant_shift_st(vt_host_t* host, float semitones) {
    if (host == nullptr) return;
    const float ratio = std::pow(2.0f, vt::clampf(semitones, -12.0f, 12.0f) / 12.0f);
    host->active_cfg.formant_shift = ratio;
    host->engine.set_formant_shift(ratio);
}

void vt_host_set_resonator_q(vt_host_t* host, float q_scale) {
    if (host == nullptr) return;
    host->active_cfg.resonator_q_scale = vt::clampf(q_scale, 0.25f, 4.0f);
    host->engine.set_resonator_q_scale(host->active_cfg.resonator_q_scale);
}

void vt_host_set_drone(vt_host_t* host, float hz, float level) {
    if (host == nullptr) return;
    host->active_cfg.drone_hz = std::max(0.0f, hz);
    host->active_cfg.drone_level = vt::clampf(level, 0.0f, 1.0f);
    host->engine.set_drone(host->active_cfg.drone_hz, host->active_cfg.drone_level);
}

}  // extern "C"
