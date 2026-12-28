#pragma once
// Maps named musical and sound-design presets (with descriptions) onto EngineConfig without altering sample rate or routing.

#include "dsp/types.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace vt {

struct PresetInfo {
    const char* name;
    const char* description;
};

inline const std::vector<PresetInfo>& list_preset_infos() {
    static const std::vector<PresetInfo> kInfos = {
        {"default",      "Balanced saw-formant vocal synth + 3-piece beatbox kit (75-800 Hz)"},
        {"bass",         "Sub-bass synth (40-800 Hz) with punchy low kick"},
        {"bass-sub",     "Deep sub-octave bass (35-800 Hz) allowing simultaneous kick+bass"},
        {"throat",       "Overtone/throat-bass harmonic voice (32-800 Hz, rough-pitch tolerant, overlap on)"},
        {"scat",         "Warm tonal-only vocal synth with breath-bypass (75-1200 Hz, drums off)"},
        {"keys",         "Soft warm-keys harmonic voice (75-1100 Hz) + beatbox kit"},
        {"harmonic",     "Pure harmonic overtone synth (40-1200 Hz, tonal-only, high-Q formants)"},
        {"drone",        "Warm vocal lead over continuous C3 Sa/Pa tonic drone (tonal-only)"},
        {"drone-only",   "Continuous Sa/Pa tonic drone bed only (override pitch via --drone-hz)"},
        {"whisper",      "High-sensitivity breath-bypass whisper-vowel & quiet beatbox preset"},
        {"whisper-tonal","Tonal-only whisper formant morphing with breath-bypass (drums off)"},
        {"tight",        "Short, dry, punchy club drum decays with standard tonal synth"},
        {"industrial",   "Dark formant-shifted saw synth + long booming metallic drums"},
        {"vocal-coach",  "Tonal-only full-harmonic vowel feedback synth (75-1400 Hz, 50% dry blend)"},
        {"beatbox-only", "Percussion-only mode (tonal synth silenced)"}
    };
    return kInfos;
}

inline const std::vector<const char*>& list_preset_names() {
    static const std::vector<const char*> kNames = []() {
        std::vector<const char*> v;
        for (const auto& info : list_preset_infos()) {
            v.push_back(info.name);
        }
        return v;
    }();
    return kNames;
}

inline std::string normalize_preset_name(const std::string& name) {
    std::string out = name;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

inline bool parse_voice_name(const std::string& name, SynthVoice& out) {
    const std::string key = normalize_preset_name(name);
    if (key == "saw" || key == "sawformant" || key == "saw-formant") {
        out = SynthVoice::SawFormant;
        return true;
    }
    if (key == "sub" || key == "subbass" || key == "sub-bass" || key == "bass") {
        out = SynthVoice::SubBass;
        return true;
    }
    if (key == "keys" || key == "warm" || key == "warmkeys" || key == "warm-keys") {
        out = SynthVoice::WarmKeys;
        return true;
    }
    if (key == "harmonic" || key == "overtone") {
        out = SynthVoice::Harmonic;
        return true;
    }
    if (key == "drone" || key == "droneonly" || key == "drone-only") {
        out = SynthVoice::DroneOnly;
        return true;
    }
    return false;
}

inline const char* voice_name(SynthVoice v) noexcept {
    switch (v) {
        case SynthVoice::SawFormant: return "saw";
        case SynthVoice::SubBass:    return "sub";
        case SynthVoice::WarmKeys:   return "keys";
        case SynthVoice::Harmonic:   return "harmonic";
        case SynthVoice::DroneOnly:  return "drone";
    }
    return "saw";
}

inline bool apply_preset(const std::string& name, EngineConfig& cfg) {
    const std::string key = normalize_preset_name(name);

    // Reset preset-owned voicing & threshold fields to baseline while preserving caller SR/routing/gain.
    cfg.dry_mix = 0.0f;
    cfg.tonal_enter_db = -50.0f;
    cfg.tonal_exit_db = -54.0f;
    cfg.perc_thresh_scale = 1.0f;
    cfg.kick_thresh_scale = 1.0f;
    cfg.snare_thresh_scale = 1.0f;
    cfg.hat_thresh_scale = 1.0f;
    cfg.perc_cooldown_ms = 35.0f;
    cfg.voicing_d_prime_exit = 0.30f;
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
        cfg.kick_thresh_scale = 1.25f;  // Reduce false kicks from lip rolls
        cfg.perc_cooldown_ms = 55.0f;
        cfg.voicing_d_prime_exit = 0.42f;
        return true;
    }
    if (key == "throat") {
        cfg.voice = SynthVoice::Harmonic;
        cfg.min_f0_hz = 32.0f;
        cfg.allow_overlap = true;
        cfg.sub_level = 0.55f;
        cfg.resonator_q_scale = 1.6f;
        cfg.voicing_d_prime_exit = 0.45f;
        cfg.kick_thresh_scale = 1.35f;
        return true;
    }
    if (key == "scat" || key == "vocal") {
        cfg.tonal_only = true;
        cfg.breath_bypass = true;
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
        cfg.max_f0_hz = 1100.0f;
        cfg.voice = SynthVoice::WarmKeys;
        cfg.drone_hz = 130.81f;  // C3 default Sa; override via --drone-hz
        cfg.drone_level = 0.22f;
        cfg.resonator_q_scale = 0.9f;
        return true;
    }
    if (key == "drone-only" || key == "tanpura") {
        cfg.tonal_only = true;
        cfg.voice = SynthVoice::DroneOnly;
        cfg.drone_hz = 130.81f;
        cfg.drone_level = 0.40f;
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
    if (key == "whisper-tonal" || key == "whisper-only") {
        cfg.tonal_only = true;
        cfg.breath_bypass = true;
        cfg.breath_gain = 1.5f;
        cfg.tonal_enter_db = -62.0f;
        cfg.tonal_exit_db = -66.0f;
        cfg.voice = SynthVoice::SawFormant;
        cfg.sub_level = 0.0f;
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
        // Full harmonic spectrum so F2 (850-3000 Hz) remains audible below ~450 Hz.
        cfg.voice = SynthVoice::SawFormant;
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
