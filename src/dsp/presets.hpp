#pragma once
// Maps named musical and sound-design presets onto EngineConfig parameter values without altering sample rate or routing.

#include "dsp/types.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace vt {

inline const std::vector<const char*>& list_preset_names() {
    static const std::vector<const char*> kNames = {
        "default",
        "bass",
        "bass-sub",
        "throat",
        "scat",
        "keys",
        "harmonic",
        "drone",
        "whisper",
        "tight",
        "industrial",
        "vocal-coach",
        "beatbox-only"
    };
    return kNames;
}

inline std::string normalize_preset_name(const std::string& name) {
    std::string out = name;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

inline bool apply_preset(const std::string& name, EngineConfig& cfg) {
    const std::string key = normalize_preset_name(name);

    // Reset preset-owned voicing & threshold fields to baseline while preserving caller SR/routing/gain.
    cfg.tonal_enter_db = -50.0f;
    cfg.tonal_exit_db = -54.0f;
    cfg.perc_thresh_scale = 1.0f;
    cfg.tonal_only = false;
    cfg.perc_only = false;
    cfg.allow_overlap = false;
    cfg.breath_bypass = false;
    cfg.min_f0_hz = 75.0f;
    cfg.max_f0_hz = 800.0f;
    cfg.voice = SynthVoice::SawFormant;
    cfg.formant_shift = 1.0f;
    cfg.resonator_q_scale = 1.0f;
    cfg.breath_gain = 1.0f;
    cfg.sub_level = 0.25f;
    cfg.drone_hz = 0.0f;
    cfg.drone_level = 0.0f;
    cfg.kick_freq_hz = 48.0f;
    cfg.kick_decay_ms = 140.0f;
    cfg.snare_freq_hz = 185.0f;
    cfg.snare_decay_ms = 75.0f;
    cfg.hat_decay_ms = 38.0f;

    if (key == "default" || key == "saw") {
        return true;
    }
    if (key == "bass" || key == "sub") {
        cfg.voice = SynthVoice::SubBass;
        cfg.min_f0_hz = 40.0f;
        cfg.sub_level = 0.85f;
        cfg.kick_freq_hz = 42.0f;
        cfg.kick_decay_ms = 180.0f;
        return true;
    }
    if (key == "bass-sub") {
        cfg.voice = SynthVoice::SubBass;
        cfg.min_f0_hz = 35.0f;
        cfg.allow_overlap = true;
        cfg.sub_level = 1.1f;
        cfg.kick_freq_hz = 40.0f;
        cfg.kick_decay_ms = 200.0f;
        return true;
    }
    if (key == "throat") {
        cfg.voice = SynthVoice::Harmonic;
        cfg.min_f0_hz = 32.0f;
        cfg.allow_overlap = true;
        cfg.sub_level = 0.55f;
        cfg.resonator_q_scale = 1.6f;
        return true;
    }
    if (key == "scat" || key == "vocal") {
        cfg.tonal_only = true;
        cfg.max_f0_hz = 1200.0f;
        cfg.voice = SynthVoice::WarmKeys;
        cfg.breath_gain = 0.8f;
        return true;
    }
    if (key == "keys" || key == "warm") {
        cfg.voice = SynthVoice::WarmKeys;
        cfg.max_f0_hz = 1100.0f;
        cfg.sub_level = 0.15f;
        cfg.resonator_q_scale = 0.8f;
        return true;
    }
    if (key == "harmonic" || key == "overtone") {
        cfg.tonal_only = true;
        cfg.min_f0_hz = 40.0f;
        cfg.max_f0_hz = 1200.0f;
        cfg.voice = SynthVoice::Harmonic;
        cfg.resonator_q_scale = 1.8f;
        cfg.sub_level = 0.10f;
        return true;
    }
    if (key == "drone") {
        cfg.tonal_only = true;
        cfg.voice = SynthVoice::WarmKeys;
        cfg.drone_hz = 130.81f;  // C3 default Sa; override via --drone-hz
        cfg.drone_level = 0.22f;
        cfg.resonator_q_scale = 0.9f;
        return true;
    }
    if (key == "whisper" || key == "breath") {
        cfg.breath_bypass = true;
        cfg.breath_gain = 1.4f;
        cfg.tonal_enter_db = -62.0f;
        cfg.tonal_exit_db = -66.0f;
        cfg.perc_thresh_scale = 0.65f;
        return true;
    }
    if (key == "tight") {
        cfg.kick_freq_hz = 56.0f;
        cfg.kick_decay_ms = 75.0f;
        cfg.snare_freq_hz = 215.0f;
        cfg.snare_decay_ms = 42.0f;
        cfg.hat_decay_ms = 20.0f;
        return true;
    }
    if (key == "industrial" || key == "metallic") {
        cfg.voice = SynthVoice::SawFormant;
        cfg.formant_shift = 0.72f;
        cfg.resonator_q_scale = 2.0f;
        cfg.kick_freq_hz = 38.0f;
        cfg.kick_decay_ms = 240.0f;
        cfg.snare_freq_hz = 160.0f;
        cfg.snare_decay_ms = 140.0f;
        cfg.hat_decay_ms = 90.0f;
        return true;
    }
    if (key == "vocal-coach" || key == "coach") {
        cfg.tonal_only = true;
        cfg.max_f0_hz = 1400.0f;
        cfg.voice = SynthVoice::WarmKeys;
        cfg.sub_level = 0.0f;
        cfg.breath_gain = 0.2f;
        cfg.dry_mix = 0.5f;
        return true;
    }
    if (key == "beatbox-only" || key == "drums") {
        cfg.perc_only = true;
        return true;
    }
    return false;
}

}  // namespace vt
