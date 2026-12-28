// Implements the thin C bridge over AuhalEngine, CoreMIDI, device registry, calibration, profiles, and WAV recording for the SwiftUI app.

#include "app/vt_host_shim.h"
#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"
#include "audio/midi_io.hpp"
#include "dsp/presets.hpp"
#include "dsp/vt_c_api.h"
#include "dsp/wav_io.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct vt_host {
    vt::AuhalEngine engine;
    vt::MidiIo midi;
    vt::WavStreamWriter recorder;
    std::mutex rec_mu;
    std::mutex midi_mu;
    std::mutex cfg_mu;
    std::vector<vt::StereoSample> rec_buf{4096};
    std::vector<vt::MidiEvent> midi_buf{256};
    vt::EngineConfig active_cfg{};
    std::atomic<bool> recording{false};
    std::atomic<bool> midi_out_active{false};
    std::atomic<bool> midi_thread_stop{false};
    std::thread midi_thread;
    std::atomic<bool> live_bypass{false};
    std::atomic<bool> prev_pedal_high{false};
    std::atomic<int> active_preset_idx{-1};
    uint32_t midi_in_ch = 0;
    uint32_t bypass_cc = 64;
    bool bypass_cc_toggle = true;
    uint32_t bypass_note = 200;
    uint32_t dry_cc = 1;
    uint32_t perc_mute_cc = 65;
    uint32_t tonal_mute_cc = 66;
    uint32_t sub_cc = 74;
    uint32_t kick_hz_cc = 200;
    uint32_t kick_decay_cc = 200;
    uint32_t snare_hz_cc = 200;
    uint32_t snare_decay_cc = 200;
    uint32_t hat_decay_cc = 200;
    std::string midi_status = "Off";
};

namespace {

void copy_str(char* buf, size_t cap, const std::string& msg) {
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

bool valid_profile_name(const std::string& name) {
    return !name.empty() && name.find('/') == std::string::npos &&
           name.find('\\') == std::string::npos && name.find("..") == std::string::npos;
}

std::string profiles_dir() {
    const char* home = std::getenv("HOME");
    return ((home != nullptr) ? std::string(home) : ".") + "/.config/voice-transducer";
}

void ensure_profiles_dir() {
    const char* home = std::getenv("HOME");
    if (home == nullptr) return;
    const std::string d1 = std::string(home) + "/.config";
    const std::string d2 = d1 + "/voice-transducer";
    mkdir(d1.c_str(), 0755);
    mkdir(d2.c_str(), 0755);
}

bool parse_double_val(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool parse_u32_val(const std::string& s, uint32_t& out) {
    if (s.empty() || s[0] == '-' || s[0] == '+') return false;
    char* end = nullptr;
    const unsigned long v = std::strtoul(s.c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || v > 0xFFFFFFFFul) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

void fill_host_cfg(const vt::EngineConfig& c, vt_host_config_t& out) {
    out.voice_id = static_cast<int>(c.voice);
    out.bypass = c.bypass ? 1 : 0;
    out.bypass_mode = (c.bypass_mode == vt::BypassMode::MuteWet) ? 1 : 0;
    out.perc_mute = c.perc_mute ? 1 : 0;
    out.tonal_mute = c.tonal_mute ? 1 : 0;
    out.tonal_only = c.tonal_only ? 1 : 0;
    out.perc_only = c.perc_only ? 1 : 0;
    out.breath_bypass = c.breath_bypass ? 1 : 0;
    out.allow_overlap = c.allow_overlap ? 1 : 0;
    out.input_gain_db = vt::lin_to_db(std::max(c.input_gain, 1e-4f));
    out.output_trim_db = vt::lin_to_db(std::max(c.output_trim, 1e-4f));
    out.noise_gate_db = c.noise_gate_db;
    out.wind_hpf_hz = c.wind_hpf_hz;
    out.min_f0_hz = c.min_f0_hz;
    out.max_f0_hz = c.max_f0_hz;
    out.voicing_d_prime = c.voicing_d_prime_exit;
    out.breath_gain = c.breath_gain;
    out.dry_mix = c.dry_mix;
    out.sub_level = c.sub_level;
    out.perc_level = c.perc_level;
    out.tonal_level = c.tonal_level;
    out.perc_thresh = c.perc_thresh_scale;
    out.kick_thresh = c.kick_thresh_scale;
    out.snare_thresh = c.snare_thresh_scale;
    out.hat_thresh = c.hat_thresh_scale;
    out.perc_cooldown_ms = c.perc_cooldown_ms;
    out.tonal_thresh_db = c.tonal_enter_db;
    out.formant_shift_st = 12.0f * std::log2(std::max(0.5f, c.formant_shift));
    out.resonator_q = c.resonator_q_scale;
    out.drone_hz = c.drone_hz;
    out.drone_level = c.drone_level;
    out.drone_ratio = c.drone_ratio;
    out.kick_hz = c.kick_freq_hz;
    out.kick_decay_ms = c.kick_decay_ms;
    out.snare_hz = c.snare_freq_hz;
    out.snare_decay_ms = c.snare_decay_ms;
    out.hat_decay_ms = c.hat_decay_ms;
}

}  // namespace

extern "C" {

const char* vt_host_version(void) {
    return VT_VERSION_STRING;
}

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

size_t vt_host_list_midi_sources(vt_name_entry_t* out, size_t max_count) {
    const auto list = vt::MidiIo::list_sources();
    if (out == nullptr || max_count == 0) return list.size();
    const size_t n = std::min(list.size(), max_count);
    for (size_t i = 0; i < n; ++i) {
        copy_str(out[i].name, sizeof(out[i].name), list[i]);
    }
    return n;
}

size_t vt_host_list_midi_destinations(vt_name_entry_t* out, size_t max_count) {
    const auto list = vt::MidiIo::list_destinations();
    if (out == nullptr || max_count == 0) return list.size();
    const size_t n = std::min(list.size(), max_count);
    for (size_t i = 0; i < n; ++i) {
        copy_str(out[i].name, sizeof(out[i].name), list[i]);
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
        copy_str(err_buf, err_cap, "Invalid host arguments");
        return 0;
    }
    const auto devs = vt::enumerate_devices();
    const auto* in_dev = find_by_id(devs, opts->in_device_id);
    if (in_dev == nullptr || in_dev->input_channels == 0) {
        copy_str(err_buf, err_cap, "Selected input device is unavailable");
        return 0;
    }

    const vt::AudioDeviceInfo* out_dev = find_by_id(devs, opts->out_device_id);
    if (!opts->no_primary_out) {
        if (out_dev == nullptr || out_dev->output_channels == 0) {
            copy_str(err_buf, err_cap, "Selected output device is unavailable");
            return 0;
        }
        if (opts->require_headphones && out_dev->is_built_in_speakers) {
            copy_str(err_buf, err_cap, "Speaker Safety Guard: plug in wired headphones or disable 'Require Headphones'.");
            return 0;
        }
    }

    std::optional<vt::AudioDeviceInfo> aux_dev;
    if (opts->aux_device_id != 0) {
        const auto* a = find_by_id(devs, opts->aux_device_id);
        if (a != nullptr && a->output_channels > 0) aux_dev = *a;
    }

    const bool want_midi_out = (opts->midi_out_target != nullptr && opts->midi_out_target[0] != '\0');
    const bool want_midi_in = (opts->midi_in_target != nullptr && opts->midi_in_target[0] != '\0');
    host->midi.stop();
    host->midi_out_active.store(false, std::memory_order_relaxed);
    host->midi_in_ch = (opts->midi_in_ch <= 16) ? opts->midi_in_ch : 0;
    host->bypass_cc = (opts->bypass_cc <= 127) ? opts->bypass_cc : 64;
    host->bypass_cc_toggle = (opts->bypass_cc_toggle != 0);
    host->bypass_note = opts->bypass_note;
    host->dry_cc = opts->dry_cc;
    host->perc_mute_cc = opts->perc_mute_cc;
    host->tonal_mute_cc = opts->tonal_mute_cc;
    host->sub_cc = opts->sub_cc;
    host->kick_hz_cc = opts->kick_hz_cc;
    host->kick_decay_cc = opts->kick_decay_cc;
    host->snare_hz_cc = opts->snare_hz_cc;
    host->snare_decay_cc = opts->snare_decay_cc;
    host->hat_decay_cc = opts->hat_decay_cc;
    host->prev_pedal_high.store(false, std::memory_order_relaxed);

    if (want_midi_out) {
        std::string merr;
        if (!host->midi.start_output(opts->midi_out_target, merr)) {
            copy_str(err_buf, err_cap, merr);
            return 0;
        }
        host->midi_out_active.store(true, std::memory_order_relaxed);
    }
    if (want_midi_in) {
        std::string merr;
        auto on_cc = [host](uint8_t ch, uint8_t cc, uint8_t val) {
            if (host->midi_in_ch != 0 && static_cast<uint32_t>(ch + 1) != host->midi_in_ch) return;
            const float norm = static_cast<float>(val) / 127.0f;
            if (cc == host->bypass_cc) {
                const bool high = (val >= 64);
                if (host->bypass_cc_toggle) {
                    const bool was_high = host->prev_pedal_high.exchange(high, std::memory_order_relaxed);
                    if (high && !was_high) {
                        const bool next = !host->live_bypass.load(std::memory_order_relaxed);
                        host->live_bypass.store(next, std::memory_order_relaxed);
                        {
                            std::lock_guard<std::mutex> lk(host->cfg_mu);
                            host->active_cfg.bypass = next;
                        }
                        host->engine.set_bypass(next);
                    }
                } else {
                    host->live_bypass.store(high, std::memory_order_relaxed);
                    {
                        std::lock_guard<std::mutex> lk(host->cfg_mu);
                        host->active_cfg.bypass = high;
                    }
                    host->engine.set_bypass(high);
                }
            } else if (host->dry_cc < 128 && cc == host->dry_cc) {
                { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.dry_mix = norm; }
                host->engine.set_dry_mix(norm);
            } else if (host->perc_mute_cc < 128 && cc == host->perc_mute_cc) {
                const bool m = (val >= 64);
                { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.perc_mute = m; }
                host->engine.set_perc_mute(m);
            } else if (host->tonal_mute_cc < 128 && cc == host->tonal_mute_cc) {
                const bool m = (val >= 64);
                { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.tonal_mute = m; }
                host->engine.set_tonal_mute(m);
            } else if (host->sub_cc < 128 && cc == host->sub_cc) {
                const float s = 2.0f * norm;
                { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.sub_level = s; }
                host->engine.set_sub_level(s);
            } else if ((host->kick_hz_cc < 128 && cc == host->kick_hz_cc) ||
                       (host->kick_decay_cc < 128 && cc == host->kick_decay_cc) ||
                       (host->snare_hz_cc < 128 && cc == host->snare_hz_cc) ||
                       (host->snare_decay_cc < 128 && cc == host->snare_decay_cc) ||
                       (host->hat_decay_cc < 128 && cc == host->hat_decay_cc)) {
                float kh = 48.0f, kd = 140.0f, sh = 185.0f, sd = 75.0f, hd = 38.0f;
                {
                    std::lock_guard<std::mutex> lk(host->cfg_mu);
                    if (host->kick_hz_cc < 128 && cc == host->kick_hz_cc) host->active_cfg.kick_freq_hz = 25.0f + 95.0f * norm;
                    if (host->kick_decay_cc < 128 && cc == host->kick_decay_cc) host->active_cfg.kick_decay_ms = 30.0f + 570.0f * norm;
                    if (host->snare_hz_cc < 128 && cc == host->snare_hz_cc) host->active_cfg.snare_freq_hz = 100.0f + 300.0f * norm;
                    if (host->snare_decay_cc < 128 && cc == host->snare_decay_cc) host->active_cfg.snare_decay_ms = 20.0f + 380.0f * norm;
                    if (host->hat_decay_cc < 128 && cc == host->hat_decay_cc) host->active_cfg.hat_decay_ms = 10.0f + 190.0f * norm;
                    kh = host->active_cfg.kick_freq_hz;
                    kd = host->active_cfg.kick_decay_ms;
                    sh = host->active_cfg.snare_freq_hz;
                    sd = host->active_cfg.snare_decay_ms;
                    hd = host->active_cfg.hat_decay_ms;
                }
                host->engine.set_drum_tuning(kh, kd, sh, sd, hd);
            }
        };
        auto on_pc = [host](uint8_t ch, uint8_t prog) {
            if (host->midi_in_ch != 0 && static_cast<uint32_t>(ch + 1) != host->midi_in_ch) return;
            const auto& infos = vt::list_preset_infos();
            if (prog < infos.size()) {
                vt::EngineConfig pc_cfg{};
                {
                    std::lock_guard<std::mutex> lk(host->cfg_mu);
                    vt::apply_preset(infos[prog].name, host->active_cfg);
                    pc_cfg = host->active_cfg;
                }
                host->engine.apply_preset_config_rt(pc_cfg);
                host->active_preset_idx.store(static_cast<int>(prog), std::memory_order_relaxed);
            }
        };
        auto on_note = [host](uint8_t ch, uint8_t note, uint8_t /*vel*/) {
            if (host->midi_in_ch != 0 && static_cast<uint32_t>(ch + 1) != host->midi_in_ch) return;
            if (host->bypass_note < 128 && note == host->bypass_note) {
                const bool next = !host->live_bypass.load(std::memory_order_relaxed);
                host->live_bypass.store(next, std::memory_order_relaxed);
                { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.bypass = next; }
                host->engine.set_bypass(next);
            }
        };
        if (!host->midi.start_input(opts->midi_in_target, on_cc, merr, on_pc, on_note)) {
            host->midi.stop();
            host->midi_out_active.store(false, std::memory_order_relaxed);
            copy_str(err_buf, err_cap, merr);
            return 0;
        }
    }
    {
        std::lock_guard<std::mutex> lk(host->midi_mu);
        if (want_midi_out && want_midi_in) host->midi_status = "Out+In Active";
        else if (want_midi_out) host->midi_status = "Out Active";
        else if (want_midi_in) host->midi_status = "In Active";
        else host->midi_status = "Off";
    }

    vt::EngineConfig start_cfg{};
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        if (opts->preset_name != nullptr && opts->preset_name[0] != '\0') {
            vt::apply_preset(opts->preset_name, host->active_cfg);
        }
        host->active_cfg.bypass = (opts->start_bypassed != 0);
        start_cfg = host->active_cfg;
    }
    host->live_bypass.store(start_cfg.bypass, std::memory_order_relaxed);
    host->active_preset_idx.store(-1, std::memory_order_relaxed);

    vt::AuhalConfig cfg{};
    cfg.input_device = *in_dev;
    if (out_dev != nullptr) cfg.output_device = *out_dev;
    cfg.aux_output_device = aux_dev;
    cfg.no_primary_out = (opts->no_primary_out != 0);
    cfg.midi_only = (opts->no_primary_out != 0 && !aux_dev.has_value() && want_midi_out);
    cfg.in_channel_1based = opts->in_channel_1based;
    cfg.out_channel_1based = (opts->out_channel_1based >= 1) ? opts->out_channel_1based : 1;
    cfg.buffer_frames = (opts->buffer_frames >= 32 && opts->buffer_frames <= 512) ? opts->buffer_frames : 64;
    cfg.follow_clock = (opts->sample_rate <= 0.0);
    cfg.sample_rate = (opts->sample_rate > 0.0) ? opts->sample_rate : 48000.0;
    cfg.stems_mode = (opts->stems_mode != 0);
    cfg.stem_layout = (opts->stem_layout == 4)
                          ? vt::StemLayout::Stereo6_3to8
                          : ((opts->stem_layout == 3)
                                 ? vt::StemLayout::Stereo8
                                 : ((opts->stem_layout == 2)
                                        ? vt::StemLayout::Compact4
                                        : ((opts->stem_layout == 1) ? vt::StemLayout::Mono6 : vt::StemLayout::Stereo12)));
    cfg.stem_start_ch_1based = (opts->stem_start_ch_1based >= 1) ? opts->stem_start_ch_1based : 1;
    cfg.dry_mix = start_cfg.dry_mix;
    cfg.dsp_config = start_cfg;
    cfg.enable_midi_events = want_midi_out;
    cfg.midi_out.drum_channel = static_cast<uint8_t>((opts->midi_drum_ch >= 1 && opts->midi_drum_ch <= 16) ? (opts->midi_drum_ch - 1) : 0);
    cfg.midi_out.tonal_channel = static_cast<uint8_t>((opts->midi_tonal_ch >= 1 && opts->midi_tonal_ch <= 16) ? (opts->midi_tonal_ch - 1) : 0);
    cfg.midi_out.kick_note = static_cast<uint8_t>((opts->midi_kick_note >= 1 && opts->midi_kick_note <= 127) ? opts->midi_kick_note : 36);
    cfg.midi_out.snare_note = static_cast<uint8_t>((opts->midi_snare_note >= 1 && opts->midi_snare_note <= 127) ? opts->midi_snare_note : 38);
    cfg.midi_out.hat_note = static_cast<uint8_t>((opts->midi_hat_note >= 1 && opts->midi_hat_note <= 127) ? opts->midi_hat_note : 42);
    cfg.midi_out.retrigger_semitones = (opts->midi_retrigger_st >= 0.5f && opts->midi_retrigger_st <= 12.0f) ? opts->midi_retrigger_st : 2.0f;
    cfg.enable_record_ring = true;

    std::string err;
    if (!host->engine.start(cfg, err)) {
        host->midi.stop();
        host->midi_out_active.store(false, std::memory_order_relaxed);
        copy_str(err_buf, err_cap, err);
        return 0;
    }

    // Start dedicated 2 ms MIDI drain thread (never wait on 50 ms UI timer).
    host->midi_thread_stop.store(true, std::memory_order_relaxed);
    if (host->midi_thread.joinable()) host->midi_thread.join();
    if (want_midi_out) {
        host->midi_thread_stop.store(false, std::memory_order_relaxed);
        host->midi_thread = std::thread([host]() {
            vt::MidiEvent local_buf[256];
            while (!host->midi_thread_stop.load(std::memory_order_relaxed)) {
                size_t n = host->engine.drain_midi_events(local_buf, 256);
                while (n > 0) {
                    host->midi.send_batch(local_buf, n);
                    n = host->engine.drain_midi_events(local_buf, 256);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
    }

    if (opts->record_wav_path != nullptr && opts->record_wav_path[0] != '\0') {
        if (!vt_host_start_recording(host, opts->record_wav_path, err_buf, err_cap)) {
            vt_host_stop(host);
            return 0;
        }
    }
    return 1;
}

void vt_host_stop(vt_host_t* host) {
    if (host == nullptr) return;
    host->engine.stop();
    host->midi_thread_stop.store(true, std::memory_order_relaxed);
    if (host->midi_thread.joinable()) {
        host->midi_thread.join();
    }
    if (host->midi_out_active.load(std::memory_order_relaxed)) {
        const size_t n = host->engine.drain_midi_events(host->midi_buf.data(), host->midi_buf.size());
        if (n > 0) host->midi.send_batch(host->midi_buf.data(), n);
        const auto offs = host->engine.active_note_offs();
        if (!offs.empty()) host->midi.send_batch(offs.data(), offs.size());
    }
    host->midi.stop();
    host->midi_out_active.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(host->midi_mu);
        host->midi_status = "Off";
    }
    vt_host_poll(host);
    vt_host_stop_recording(host);
}

void vt_host_poll(vt_host_t* host) {
    if (host == nullptr) return;
    // MIDI events are drained on the dedicated 2 ms midi_thread when running.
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
    out->sr_changed = host->engine.sample_rate_changed() ? 1 : 0;
    out->clock_mismatch = st.clock_mismatch ? 1 : 0;
    out->bypass = host->live_bypass.load(std::memory_order_relaxed) ? 1 : 0;
    out->active_preset_idx = host->active_preset_idx.load(std::memory_order_relaxed);
    out->in_db = vt::lin_to_db(st.in_clean_rms);
    out->in_raw_peak_db = vt::lin_to_db(st.in_raw_peak_abs);
    out->in_peak_db = vt::lin_to_db(st.in_clean_peak_abs);
    out->out_db = vt::lin_to_db(st.out_rms);
    out->out_peak_db = vt::lin_to_db(st.out_peak_abs);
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
    {
        std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(host->midi_mu));
        copy_str(out->midi_status, sizeof(out->midi_status), host->midi_status);
    }
}

int vt_host_start_recording(vt_host_t* host, const char* path, char* err_buf, size_t err_cap) {
    if (host == nullptr || path == nullptr || path[0] == '\0') return 0;
    std::lock_guard<std::mutex> lk(host->rec_mu);
    std::string err;
    const uint32_t sr = static_cast<uint32_t>(std::lround(host->engine.snapshot_stats().engine_sr));
    if (!host->recorder.open(path, sr > 0 ? sr : 48000u, err)) {
        copy_str(err_buf, err_cap, err);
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
    vt::EngineConfig pc{};
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        ok = vt::apply_preset(name, host->active_cfg);
        if (ok) pc = host->active_cfg;
    }
    if (ok) {
        host->active_preset_idx.store(-1, std::memory_order_relaxed);
        host->engine.apply_preset_config_rt(pc);
    }
}

void vt_host_get_active_config(const vt_host_t* host, vt_host_config_t* out) {
    if (host == nullptr || out == nullptr) return;
    std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(host->cfg_mu));
    fill_host_cfg(host->active_cfg, *out);
}

void vt_host_set_voice(vt_host_t* host, int voice_id) {
    if (host == nullptr) return;
    const auto v = static_cast<vt::SynthVoice>(vt::clampf(static_cast<float>(voice_id), 0.0f, 4.0f));
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.voice = v; }
    host->engine.set_voice(v);
}

void vt_host_set_bypass(vt_host_t* host, int bypass) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.bypass = (bypass != 0); }
    host->live_bypass.store(bypass != 0, std::memory_order_relaxed);
    host->engine.set_bypass(bypass != 0);
}

void vt_host_set_bypass_mode(vt_host_t* host, int mode) {
    if (host == nullptr) return;
    const auto m = (mode == 1) ? vt::BypassMode::MuteWet : vt::BypassMode::Dry;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.bypass_mode = m; }
    host->engine.set_bypass_mode(m);
}

void vt_host_set_perc_mute(vt_host_t* host, int mute) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.perc_mute = (mute != 0); }
    host->engine.set_perc_mute(mute != 0);
}

void vt_host_set_tonal_mute(vt_host_t* host, int mute) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.tonal_mute = (mute != 0); }
    host->engine.set_tonal_mute(mute != 0);
}

void vt_host_set_tonal_only(vt_host_t* host, int on) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.tonal_only = (on != 0); }
    host->engine.set_tonal_only(on != 0);
}

void vt_host_set_perc_only(vt_host_t* host, int on) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.perc_only = (on != 0); }
    host->engine.set_perc_only(on != 0);
}

void vt_host_set_breath_bypass(vt_host_t* host, int on) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.breath_bypass = (on != 0); }
    host->engine.set_breath_bypass(on != 0);
}

void vt_host_set_allow_overlap(vt_host_t* host, int on) {
    if (host == nullptr) return;
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.allow_overlap = (on != 0); }
    host->engine.set_allow_overlap(on != 0);
}

void vt_host_set_input_gain_db(vt_host_t* host, float db) {
    if (host == nullptr) return;
    const float lin = vt::db_to_lin(vt::clampf(db, -24.0f, 36.0f));
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.input_gain = lin; }
    host->engine.set_input_gain(lin);
}

void vt_host_set_output_trim_db(vt_host_t* host, float db) {
    if (host == nullptr) return;
    const float lin = vt::db_to_lin(vt::clampf(db, -24.0f, 24.0f));
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.output_trim = lin; }
    host->engine.set_output_trim(lin);
}

void vt_host_set_noise_gate_db(vt_host_t* host, float db) {
    if (host == nullptr) return;
    const float val = vt::clampf(db, -96.0f, -6.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.noise_gate_db = val; }
    host->engine.set_noise_gate_db(val);
}

void vt_host_set_wind_hpf_hz(vt_host_t* host, float hz) {
    if (host == nullptr) return;
    const float val = vt::clampf(hz, 5.0f, 300.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.wind_hpf_hz = val; }
    host->engine.set_wind_hpf_hz(val);
}

void vt_host_set_f0_range(vt_host_t* host, float min_hz, float max_hz) {
    if (host == nullptr) return;
    const float lo = vt::clampf(min_hz, 30.0f, 200.0f);
    const float hi = vt::clampf(max_hz, std::max(200.0f, lo + 50.0f), 2000.0f);
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.min_f0_hz = lo;
        host->active_cfg.max_f0_hz = hi;
    }
    host->engine.set_f0_range(lo, hi);
}

void vt_host_set_voicing_d_prime(vt_host_t* host, float d_prime_exit) {
    if (host == nullptr) return;
    float enter_db = -50.0f, exit_db = -54.0f;
    const float d = vt::clampf(d_prime_exit, 0.20f, 0.65f);
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.voicing_d_prime_exit = d;
        enter_db = host->active_cfg.tonal_enter_db;
        exit_db = host->active_cfg.tonal_exit_db;
    }
    host->engine.set_tonal_thresholds_db(enter_db, exit_db, d);
}

void vt_host_set_breath_gain(vt_host_t* host, float gain) {
    if (host == nullptr) return;
    const float val = vt::clampf(gain, 0.0f, 2.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.breath_gain = val; }
    host->engine.set_breath_gain(val);
}

void vt_host_set_dry_mix(vt_host_t* host, float mix) {
    if (host == nullptr) return;
    const float val = vt::clampf(mix, 0.0f, 1.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.dry_mix = val; }
    host->engine.set_dry_mix(val);
}

void vt_host_set_sub_level(vt_host_t* host, float level) {
    if (host == nullptr) return;
    const float val = vt::clampf(level, 0.0f, 2.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.sub_level = val; }
    host->engine.set_sub_level(val);
}

void vt_host_set_perc_level(vt_host_t* host, float level) {
    if (host == nullptr) return;
    const float val = vt::clampf(level, 0.0f, 2.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.perc_level = val; }
    host->engine.set_perc_level(val);
}

void vt_host_set_tonal_level(vt_host_t* host, float level) {
    if (host == nullptr) return;
    const float val = vt::clampf(level, 0.0f, 2.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.tonal_level = val; }
    host->engine.set_tonal_level(val);
}

void vt_host_set_perc_thresh(vt_host_t* host, float scale) {
    if (host == nullptr) return;
    float g = vt::clampf(scale, 0.1f, 4.0f), k = 1.0f, s = 1.0f, h = 1.0f, cd = 35.0f;
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.perc_thresh_scale = g;
        k = host->active_cfg.kick_thresh_scale;
        s = host->active_cfg.snare_thresh_scale;
        h = host->active_cfg.hat_thresh_scale;
        cd = host->active_cfg.perc_cooldown_ms;
    }
    host->engine.set_perc_thresh(g, k, s, h, cd);
}

void vt_host_set_band_thresh(vt_host_t* host, float global_s, float kick_s, float snare_s, float hat_s, float cooldown_ms) {
    if (host == nullptr) return;
    const float g = vt::clampf(global_s, 0.1f, 4.0f);
    const float k = vt::clampf(kick_s, 0.25f, 4.0f);
    const float s = vt::clampf(snare_s, 0.25f, 4.0f);
    const float h = vt::clampf(hat_s, 0.25f, 4.0f);
    const float cd = vt::clampf(cooldown_ms, 15.0f, 200.0f);
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.perc_thresh_scale = g;
        host->active_cfg.kick_thresh_scale = k;
        host->active_cfg.snare_thresh_scale = s;
        host->active_cfg.hat_thresh_scale = h;
        host->active_cfg.perc_cooldown_ms = cd;
    }
    host->engine.set_perc_thresh(g, k, s, h, cd);
}

void vt_host_set_tonal_thresh_db(vt_host_t* host, float enter_db) {
    if (host == nullptr) return;
    const float e = vt::clampf(enter_db, -80.0f, -10.0f);
    const float x = e - 4.0f;
    float d = 0.30f;
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.tonal_enter_db = e;
        host->active_cfg.tonal_exit_db = x;
        d = host->active_cfg.voicing_d_prime_exit;
    }
    host->engine.set_tonal_thresholds_db(e, x, d);
}

void vt_host_set_formant_shift_st(vt_host_t* host, float semitones) {
    if (host == nullptr) return;
    const float ratio = std::pow(2.0f, vt::clampf(semitones, -12.0f, 12.0f) / 12.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.formant_shift = ratio; }
    host->engine.set_formant_shift(ratio);
}

void vt_host_set_resonator_q(vt_host_t* host, float q_scale) {
    if (host == nullptr) return;
    const float val = vt::clampf(q_scale, 0.25f, 4.0f);
    { std::lock_guard<std::mutex> lk(host->cfg_mu); host->active_cfg.resonator_q_scale = val; }
    host->engine.set_resonator_q_scale(val);
}

void vt_host_set_drone(vt_host_t* host, float hz, float level) {
    if (host == nullptr) return;
    float ratio = 1.5f;
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        ratio = host->active_cfg.drone_ratio;
    }
    vt_host_set_drone_full(host, hz, level, ratio);
}

void vt_host_set_drone_full(vt_host_t* host, float hz, float level, float ratio) {
    if (host == nullptr) return;
    const float chz = std::max(0.0f, hz);
    const float clv = vt::clampf(level, 0.0f, 1.0f);
    const float cr = vt::clampf(ratio, 1.0f, 2.0f);
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.drone_hz = chz;
        host->active_cfg.drone_level = clv;
        host->active_cfg.drone_ratio = cr;
    }
    host->engine.set_drone(chz, clv, cr);
}

void vt_host_set_drum_tuning(vt_host_t* host, float kick_hz, float kick_decay_ms,
                             float snare_hz, float snare_decay_ms, float hat_decay_ms) {
    if (host == nullptr) return;
    const float kh = vt::clampf(kick_hz, 25.0f, 120.0f);
    const float kd = vt::clampf(kick_decay_ms, 30.0f, 600.0f);
    const float sh = vt::clampf(snare_hz, 100.0f, 400.0f);
    const float sd = vt::clampf(snare_decay_ms, 20.0f, 400.0f);
    const float hd = vt::clampf(hat_decay_ms, 10.0f, 200.0f);
    {
        std::lock_guard<std::mutex> lk(host->cfg_mu);
        host->active_cfg.kick_freq_hz = kh;
        host->active_cfg.kick_decay_ms = kd;
        host->active_cfg.snare_freq_hz = sh;
        host->active_cfg.snare_decay_ms = sd;
        host->active_cfg.hat_decay_ms = hd;
    }
    host->engine.set_drum_tuning(kh, kd, sh, sd, hd);
}

int vt_host_calibrate_room(uint32_t in_device_id,
                           uint32_t out_device_id,
                           uint32_t in_ch_1based,
                           float seconds,
                           float input_gain_db,
                           float* out_gate_db,
                           float* out_hpf_hz,
                           float* out_thresh_db,
                           float* out_perc_thresh,
                           char* err_buf,
                           size_t err_cap) {
    const auto devs = vt::enumerate_devices();
    const auto* in_dev = find_by_id(devs, in_device_id);
    const auto* out_dev = find_by_id(devs, out_device_id);
    if (in_dev == nullptr || in_dev->input_channels == 0) {
        copy_str(err_buf, err_cap, "Calibration input device unavailable");
        return 0;
    }
    vt::AuhalConfig cfg{};
    cfg.input_device = *in_dev;
    if (out_dev != nullptr && out_dev->output_channels > 0) {
        cfg.output_device = *out_dev;
    } else {
        cfg.no_primary_out = true;
        cfg.midi_only = true;
    }
    cfg.in_channel_1based = in_ch_1based;
    cfg.follow_clock = true;
    cfg.dsp_config.input_gain = vt::db_to_lin(vt::clampf(input_gain_db, -24.0f, 36.0f));
    cfg.dsp_config.bypass = true;
    cfg.dsp_config.bypass_mode = vt::BypassMode::MuteWet;

    vt::AuhalEngine engine;
    std::string err;
    if (!engine.start(cfg, err)) {
        copy_str(err_buf, err_cap, err);
        return 0;
    }
    const float dur = vt::clampf(seconds, 0.5f, 10.0f);
    double rms_sum = 0.0;
    float peak_max = 0.0f;
    size_t count = 0;
    const auto end_t = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(static_cast<int>(dur * 1000.0f));
    while (std::chrono::steady_clock::now() < end_t) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const auto st = engine.snapshot_stats();
        rms_sum += st.in_clean_rms;
        peak_max = std::max(peak_max, st.in_clean_peak_abs);
        ++count;
    }
    engine.stop();

    const float avg_rms = count > 0 ? static_cast<float>(rms_sum / count) : 0.0f;
    const float avg_db = vt::lin_to_db(avg_rms);
    const float peak_db = vt::lin_to_db(peak_max);
    const float impulse_ratio = (avg_rms > 1e-6f) ? (peak_max / avg_rms) : 1.0f;
    const float ratio_term = (impulse_ratio > 4.0f) ? (1.0f + 0.08f * (impulse_ratio - 4.0f)) : 1.0f;
    const float floor_term = (peak_db > -36.0f) ? (1.0f + 0.04f * (peak_db + 36.0f)) : 1.0f;
    const float rec_perc = std::clamp(std::round(std::max(ratio_term, floor_term) * 20.0f) / 20.0f, 0.5f, 3.0f);
    if (out_gate_db) *out_gate_db = std::clamp(std::ceil(peak_db + 4.0f), -80.0f, -18.0f);
    if (out_thresh_db) *out_thresh_db = std::clamp(std::ceil(avg_db + 10.0f), -70.0f, -20.0f);
    if (out_hpf_hz) *out_hpf_hz = (avg_db > -55.0f) ? 80.0f : 40.0f;
    if (out_perc_thresh) *out_perc_thresh = rec_perc;
    return 1;
}

size_t vt_host_list_profiles(vt_name_entry_t* out, size_t max_count) {
    std::vector<std::string> names;
    DIR* dir = opendir(profiles_dir().c_str());
    if (dir == nullptr) return 0;
    while (struct dirent* ent = readdir(dir)) {
        std::string fn(ent->d_name);
        if (fn.size() > 4 && fn.substr(fn.size() - 4) == ".cfg") {
            names.push_back(fn.substr(0, fn.size() - 4));
        }
    }
    closedir(dir);
    std::sort(names.begin(), names.end());
    if (out == nullptr || max_count == 0) return names.size();
    const size_t n = std::min(names.size(), max_count);
    for (size_t i = 0; i < n; ++i) {
        copy_str(out[i].name, sizeof(out[i].name), names[i]);
    }
    return n;
}

int vt_host_save_profile(const char* name, const vt_profile_state_t* state, char* err_buf, size_t err_cap) {
    if (name == nullptr || state == nullptr || !valid_profile_name(name)) {
        copy_str(err_buf, err_cap, "Invalid profile name");
        return 0;
    }
    ensure_profiles_dir();
    const std::string path = profiles_dir() + "/" + name + ".cfg";
    std::ofstream ofs(path);
    if (!ofs.is_open()) {
        copy_str(err_buf, err_cap, "Unable to write profile: " + path);
        return 0;
    }
    const auto& d = state->dsp;
    ofs << "in=" << state->in_name << "\n"
        << "out=" << state->out_name << "\n"
        << "aux_out=" << state->aux_name << "\n"
        << "no_primary_out=" << (state->no_primary_out ? 1 : 0) << "\n"
        << "exact=1\n"
        << "in_ch=" << state->in_ch << "\n"
        << "out_ch=" << (state->out_ch ? state->out_ch : 1) << "\n"
        << "stem_start_ch=" << (state->stem_start_ch ? state->stem_start_ch : 1) << "\n"
        << "stem_layout=" << (state->stem_layout == 4 ? "stereo6_3to8" : (state->stem_layout == 3 ? "stereo8" : (state->stem_layout == 2 ? "compact4" : (state->stem_layout == 1 ? "mono6" : "stereo12")))) << "\n"
        << "buffer=" << (state->buffer_frames ? state->buffer_frames : 64) << "\n"
        << "sr=" << (state->sample_rate > 0 ? state->sample_rate : 48000.0) << "\n"
        << "follow_clock=" << (state->sample_rate <= 0 ? 1 : 0) << "\n"
        << "stems=" << (state->stems_mode ? 1 : 0) << "\n"
        << "require_headphones=" << (state->require_headphones ? 1 : 0) << "\n"
        << "preset=" << state->preset_name << "\n"
        << "voice=" << vt::voice_name(static_cast<vt::SynthVoice>(vt::clampf(static_cast<float>(d.voice_id), 0.0f, 4.0f))) << "\n"
        << "dry_mix=" << d.dry_mix << "\n"
        << "input_gain_db=" << d.input_gain_db << "\n"
        << "output_trim_db=" << d.output_trim_db << "\n"
        << "perc_level=" << d.perc_level << "\n"
        << "tonal_level=" << d.tonal_level << "\n"
        << "thresh_db=" << d.tonal_thresh_db << "\n"
        << "perc_thresh=" << d.perc_thresh << "\n"
        << "kick_thresh=" << d.kick_thresh << "\n"
        << "snare_thresh=" << d.snare_thresh << "\n"
        << "hat_thresh=" << d.hat_thresh << "\n"
        << "perc_cooldown=" << d.perc_cooldown_ms << "\n"
        << "voicing_d_prime=" << d.voicing_d_prime << "\n"
        << "gate_db=" << d.noise_gate_db << "\n"
        << "hpf_hz=" << d.wind_hpf_hz << "\n"
        << "tonal_only=" << (d.tonal_only ? 1 : 0) << "\n"
        << "perc_only=" << (d.perc_only ? 1 : 0) << "\n"
        << "allow_overlap=" << (d.allow_overlap ? 1 : 0) << "\n"
        << "breath_bypass=" << (d.breath_bypass ? 1 : 0) << "\n"
        << "min_f0=" << d.min_f0_hz << "\n"
        << "max_f0=" << d.max_f0_hz << "\n"
        << "formant_shift=" << std::pow(2.0f, d.formant_shift_st / 12.0f) << "\n"
        << "resonator_q=" << d.resonator_q << "\n"
        << "breath_gain=" << d.breath_gain << "\n"
        << "sub_level=" << d.sub_level << "\n"
        << "drone_hz=" << d.drone_hz << "\n"
        << "drone_level=" << d.drone_level << "\n"
        << "drone_ratio=" << d.drone_ratio << "\n"
        << "kick_hz=" << d.kick_hz << "\n"
        << "kick_decay=" << d.kick_decay_ms << "\n"
        << "snare_hz=" << d.snare_hz << "\n"
        << "snare_decay=" << d.snare_decay_ms << "\n"
        << "hat_decay=" << d.hat_decay_ms << "\n"
        << "bypass_mode=" << (d.bypass_mode == 1 ? "mute" : "dry") << "\n"
        << "midi_out=" << state->midi_out << "\n"
        << "midi_in=" << state->midi_in << "\n"
        << "midi_in_ch=" << (state->midi_in_ch ? std::to_string(state->midi_in_ch) : "all") << "\n"
        << "midi_drum_ch=" << (state->midi_drum_ch ? state->midi_drum_ch : 1) << "\n"
        << "midi_tonal_ch=" << (state->midi_tonal_ch ? state->midi_tonal_ch : 1) << "\n"
        << "midi_kick=" << (state->midi_kick_note ? state->midi_kick_note : 36) << "\n"
        << "midi_snare=" << (state->midi_snare_note ? state->midi_snare_note : 38) << "\n"
        << "midi_hat=" << (state->midi_hat_note ? state->midi_hat_note : 42) << "\n"
        << "midi_retrigger_st=" << (state->midi_retrigger_st >= 0.5f ? state->midi_retrigger_st : 2.0f) << "\n"
        << "bypass_cc=" << state->bypass_cc << "\n"
        << "bypass_cc_mode=" << (state->bypass_cc_toggle ? "toggle" : "hold") << "\n"
        << "bypass_note=" << state->bypass_note << "\n"
        << "dry_cc=" << state->dry_cc << "\n"
        << "perc_mute_cc=" << state->perc_mute_cc << "\n"
        << "tonal_mute_cc=" << state->tonal_mute_cc << "\n"
        << "sub_cc=" << state->sub_cc << "\n"
        << "kick_hz_cc=" << state->kick_hz_cc << "\n"
        << "kick_decay_cc=" << state->kick_decay_cc << "\n"
        << "snare_hz_cc=" << state->snare_hz_cc << "\n"
        << "snare_decay_cc=" << state->snare_decay_cc << "\n"
        << "hat_decay_cc=" << state->hat_decay_cc << "\n";
    return 1;
}

int vt_host_load_profile(const char* name, vt_profile_state_t* state, char* err_buf, size_t err_cap) {
    if (name == nullptr || state == nullptr || !valid_profile_name(name)) {
        copy_str(err_buf, err_cap, "Invalid profile name");
        return 0;
    }
    const std::string path = profiles_dir() + "/" + name + ".cfg";
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        copy_str(err_buf, err_cap, "Unable to open profile: " + path);
        return 0;
    }
    vt::EngineConfig cfg{};
    std::memset(state, 0, sizeof(*state));
    state->out_ch = 1;
    state->stem_start_ch = 1;
    state->buffer_frames = 64;
    state->sample_rate = 0.0;
    state->require_headphones = 1;
    state->midi_in_ch = 0;
    state->midi_drum_ch = 1;
    state->midi_tonal_ch = 1;
    state->midi_kick_note = 36;
    state->midi_snare_note = 38;
    state->midi_hat_note = 42;
    state->midi_retrigger_st = 2.0f;
    state->bypass_cc = 64;
    state->bypass_cc_toggle = 1;
    state->bypass_note = 200;
    state->dry_cc = 1;
    state->perc_mute_cc = 65;
    state->tonal_mute_cc = 66;
    state->sub_cc = 74;
    state->kick_hz_cc = 200;
    state->kick_decay_cc = 200;
    state->snare_hz_cc = 200;
    state->snare_decay_cc = 200;
    state->hat_decay_cc = 200;
    copy_str(state->preset_name, sizeof(state->preset_name), "default");

    bool follow_clock = false;
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#') continue;
        lines.push_back(line);
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (line.substr(0, eq) == "preset") {
            const std::string v = line.substr(eq + 1);
            copy_str(state->preset_name, sizeof(state->preset_name), v);
            vt::apply_preset(v, cfg);
        }
    }
    for (const auto& entry : lines) {
        const size_t eq = entry.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = entry.substr(0, eq);
        const std::string v = entry.substr(eq + 1);
        double d = 0.0;
        uint32_t u = 0;
        vt::SynthVoice sv{};
        if (k == "preset") continue;
        else if (k == "in") copy_str(state->in_name, sizeof(state->in_name), v);
        else if (k == "out") copy_str(state->out_name, sizeof(state->out_name), v);
        else if (k == "aux_out") copy_str(state->aux_name, sizeof(state->aux_name), v);
        else if (k == "no_primary_out") state->no_primary_out = (v == "1") ? 1 : 0;
        else if (k == "in_ch") {
            if (v == "all" || v == "0") state->in_ch = 0;
            else if (parse_u32_val(v, u)) state->in_ch = u;
        }
        else if (k == "out_ch" && parse_u32_val(v, u) && u >= 1) state->out_ch = u;
        else if (k == "stem_start_ch" && parse_u32_val(v, u) && u >= 1) state->stem_start_ch = u;
        else if (k == "stem_layout") state->stem_layout = (v == "stereo6_3to8") ? 4 : ((v == "stereo8") ? 3 : ((v == "compact4") ? 2 : (v == "mono6" ? 1 : 0)));
        else if (k == "buffer" && parse_u32_val(v, u)) state->buffer_frames = u;
        else if (k == "sr" && parse_double_val(v, d)) state->sample_rate = d;
        else if (k == "follow_clock") follow_clock = (v == "1");
        else if (k == "stems") state->stems_mode = (v == "1") ? 1 : 0;
        else if (k == "require_headphones") state->require_headphones = (v == "1") ? 1 : 0;
        else if (k == "voice" && vt::parse_voice_name(v, sv)) cfg.voice = sv;
        else if (k == "dry_mix" && parse_double_val(v, d)) cfg.dry_mix = static_cast<float>(d);
        else if (k == "input_gain_db" && parse_double_val(v, d)) cfg.input_gain = vt::db_to_lin(static_cast<float>(d));
        else if (k == "output_trim_db" && parse_double_val(v, d)) cfg.output_trim = vt::db_to_lin(static_cast<float>(d));
        else if (k == "perc_level" && parse_double_val(v, d)) cfg.perc_level = static_cast<float>(d);
        else if (k == "tonal_level" && parse_double_val(v, d)) cfg.tonal_level = static_cast<float>(d);
        else if (k == "thresh_db" && parse_double_val(v, d)) { cfg.tonal_enter_db = static_cast<float>(d); cfg.tonal_exit_db = static_cast<float>(d - 4.0); }
        else if (k == "perc_thresh" && parse_double_val(v, d)) cfg.perc_thresh_scale = static_cast<float>(d);
        else if (k == "kick_thresh" && parse_double_val(v, d)) cfg.kick_thresh_scale = static_cast<float>(d);
        else if (k == "snare_thresh" && parse_double_val(v, d)) cfg.snare_thresh_scale = static_cast<float>(d);
        else if (k == "hat_thresh" && parse_double_val(v, d)) cfg.hat_thresh_scale = static_cast<float>(d);
        else if (k == "perc_cooldown" && parse_double_val(v, d)) cfg.perc_cooldown_ms = static_cast<float>(d);
        else if (k == "voicing_d_prime" && parse_double_val(v, d)) cfg.voicing_d_prime_exit = static_cast<float>(d);
        else if (k == "gate_db" && parse_double_val(v, d)) cfg.noise_gate_db = static_cast<float>(d);
        else if (k == "hpf_hz" && parse_double_val(v, d)) cfg.wind_hpf_hz = static_cast<float>(d);
        else if (k == "tonal_only") cfg.tonal_only = (v == "1");
        else if (k == "perc_only") cfg.perc_only = (v == "1");
        else if (k == "allow_overlap") cfg.allow_overlap = (v == "1");
        else if (k == "breath_bypass") cfg.breath_bypass = (v == "1");
        else if (k == "min_f0" && parse_double_val(v, d)) cfg.min_f0_hz = static_cast<float>(d);
        else if (k == "max_f0" && parse_double_val(v, d)) cfg.max_f0_hz = static_cast<float>(d);
        else if (k == "formant_shift" && parse_double_val(v, d)) cfg.formant_shift = static_cast<float>(d);
        else if (k == "resonator_q" && parse_double_val(v, d)) cfg.resonator_q_scale = static_cast<float>(d);
        else if (k == "breath_gain" && parse_double_val(v, d)) cfg.breath_gain = static_cast<float>(d);
        else if (k == "sub_level" && parse_double_val(v, d)) cfg.sub_level = static_cast<float>(d);
        else if (k == "drone_hz" && parse_double_val(v, d)) cfg.drone_hz = static_cast<float>(d);
        else if (k == "drone_level" && parse_double_val(v, d)) cfg.drone_level = static_cast<float>(d);
        else if (k == "drone_ratio" && parse_double_val(v, d)) cfg.drone_ratio = static_cast<float>(d);
        else if (k == "kick_hz" && parse_double_val(v, d)) cfg.kick_freq_hz = static_cast<float>(d);
        else if (k == "kick_decay" && parse_double_val(v, d)) cfg.kick_decay_ms = static_cast<float>(d);
        else if (k == "snare_hz" && parse_double_val(v, d)) cfg.snare_freq_hz = static_cast<float>(d);
        else if (k == "snare_decay" && parse_double_val(v, d)) cfg.snare_decay_ms = static_cast<float>(d);
        else if (k == "hat_decay" && parse_double_val(v, d)) cfg.hat_decay_ms = static_cast<float>(d);
        else if (k == "bypass_mode") cfg.bypass_mode = (v == "mute") ? vt::BypassMode::MuteWet : vt::BypassMode::Dry;
        else if (k == "midi_out") copy_str(state->midi_out, sizeof(state->midi_out), v);
        else if (k == "midi_in") copy_str(state->midi_in, sizeof(state->midi_in), v);
        else if (k == "midi_in_ch") {
            if (v == "all" || v == "0") state->midi_in_ch = 0;
            else if (parse_u32_val(v, u) && u >= 1 && u <= 16) state->midi_in_ch = u;
        }
        else if (k == "midi_drum_ch" && parse_u32_val(v, u) && u >= 1 && u <= 16) state->midi_drum_ch = u;
        else if (k == "midi_tonal_ch" && parse_u32_val(v, u) && u >= 1 && u <= 16) state->midi_tonal_ch = u;
        else if (k == "midi_kick" && parse_u32_val(v, u) && u >= 1 && u <= 127) state->midi_kick_note = u;
        else if (k == "midi_snare" && parse_u32_val(v, u) && u >= 1 && u <= 127) state->midi_snare_note = u;
        else if (k == "midi_hat" && parse_u32_val(v, u) && u >= 1 && u <= 127) state->midi_hat_note = u;
        else if (k == "midi_retrigger_st" && parse_double_val(v, d)) state->midi_retrigger_st = vt::clampf(static_cast<float>(d), 0.5f, 12.0f);
        else if (k == "bypass_cc" && parse_u32_val(v, u) && u <= 127) state->bypass_cc = u;
        else if (k == "bypass_cc_mode") state->bypass_cc_toggle = (v != "hold") ? 1 : 0;
        else if (k == "bypass_note" && parse_u32_val(v, u) && u <= 127) state->bypass_note = u;
        else if (k == "dry_cc" && parse_u32_val(v, u) && u <= 127) state->dry_cc = u;
        else if (k == "perc_mute_cc" && parse_u32_val(v, u) && u <= 127) state->perc_mute_cc = u;
        else if (k == "tonal_mute_cc" && parse_u32_val(v, u) && u <= 127) state->tonal_mute_cc = u;
        else if (k == "sub_cc" && parse_u32_val(v, u) && u <= 127) state->sub_cc = u;
        else if (k == "kick_hz_cc" && parse_u32_val(v, u) && u <= 127) state->kick_hz_cc = u;
        else if (k == "kick_decay_cc" && parse_u32_val(v, u) && u <= 127) state->kick_decay_cc = u;
        else if (k == "snare_hz_cc" && parse_u32_val(v, u) && u <= 127) state->snare_hz_cc = u;
        else if (k == "snare_decay_cc" && parse_u32_val(v, u) && u <= 127) state->snare_decay_cc = u;
        else if (k == "hat_decay_cc" && parse_u32_val(v, u) && u <= 127) state->hat_decay_cc = u;
    }
    if (follow_clock) state->sample_rate = 0.0;
    fill_host_cfg(cfg, state->dsp);
    return 1;
}

}  // extern "C"