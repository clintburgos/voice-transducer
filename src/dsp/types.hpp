#pragma once
// Defines causal feature/control structs, fixed capacity bounds, and real-time finite/denormal/clamp safety primitives.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace vt {

inline constexpr size_t kMaxBlockFrames = 4096;
inline constexpr float kDefaultSampleRate = 48000.0f;
inline constexpr float kMinSampleRate = 8000.0f;
inline constexpr float kMaxSampleRate = 192000.0f;
inline constexpr float kDenormalThreshold = 1e-20f;
inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;

enum class DrumClass : uint8_t {
    None = 0,
    Kick,
    Snare,
    HiHat
};

struct PercussionFeatures {
    bool triggered = false;
    DrumClass drum = DrumClass::None;
    float velocity = 0.0f;
    float noisiness = 0.0f;
    float transient = 0.0f;
    bool suppress_tonal = false;
};

struct TonalFeatures {
    bool voiced = false;
    bool new_onset = false;
    float f0_hz = 110.0f;
    float env = 0.0f;
    float noisiness = 0.0f;
    float accent = 0.0f;
    float f1_hz = 500.0f;
    float f2_hz = 1500.0f;
};

struct SafetyMetrics {
    float peak_abs = 0.0f;
    float input_peak_abs = 0.0f;
    float max_gr_db = 0.0f;
    float gate_gain = 1.0f;
    uint64_t non_finite_count = 0;
    uint64_t clipped_count = 0;
};

enum class BypassMode : uint8_t {
    Dry = 0,     // Crossfade to post-gain/post-gate dry signal
    MuteWet = 1  // Crossfade wet synth output to silence (for mixer aux send/returns)
};

enum class SynthVoice : uint8_t {
    SawFormant = 0,
    SubBass,
    WarmKeys,
    Harmonic,
    DroneOnly
};

struct StereoSample {
    float l = 0.0f;
    float r = 0.0f;
};

struct StemOutputs {
    StereoSample kick{};
    StereoSample snare{};
    StereoSample hat{};
    StereoSample tonal{};
    StereoSample dry{};
    StereoSample mix{};
};

struct EngineConfig {
    float sample_rate = 48000.0f;
    float dry_mix = 0.0f;

    // Input conditioning & thresholds.
    float input_gain = 1.0f;          // Linear gain multiplier (default 1.0 = 0 dB)
    float output_trim = 1.0f;         // Linear output trim before soft limiter (default 1.0 = 0 dB)
    float noise_gate_db = -96.0f;     // Stage-bleed input gate threshold (<= -90 disables)
    float wind_hpf_hz = 5.0f;         // Causal 1st-order rumble/wind HPF cutoff
    float tonal_enter_db = -50.0f;    // Tonal voicing entry threshold (dBFS)
    float tonal_exit_db = -54.0f;     // Tonal voicing exit threshold (dBFS)
    float perc_thresh_scale = 1.0f;   // Global multiplier on percussion onset thresholds (<1 more sensitive)
    float kick_thresh_scale = 1.0f;   // Per-band kick onset threshold multiplier
    float snare_thresh_scale = 1.0f;  // Per-band snare onset threshold multiplier
    float hat_thresh_scale = 1.0f;    // Per-band hi-hat onset threshold multiplier
    float perc_cooldown_ms = 35.0f;   // Retrigger cooldown in ms [15..200]
    float voicing_d_prime_exit = 0.30f; // CMNDF unvoicing threshold [0.20..0.65] (higher tracks rough throat bass)

    // Mode toggles.
    bool tonal_only = false;          // Disable percussion triggers & suppression
    bool perc_only = false;           // Disable tonal synth output
    bool allow_overlap = false;       // Do not duck tonal tracker during percussion hits
    bool breath_bypass = false;       // Keep breath+formant resonators active while unvoiced

    // Pitch tracker range.
    float min_f0_hz = 75.0f;          // Lowest tracked fundamental [30..200]
    float max_f0_hz = 800.0f;         // Highest tracked fundamental [200..2000]

    // Tonal synth voicing.
    SynthVoice voice = SynthVoice::SawFormant;
    float formant_shift = 1.0f;       // Ratio applied to F1/F2 centers [0.5..2.0]
    float resonator_q_scale = 1.0f;   // Multiplier on F1/F2 SVF Q [0.25..4.0]
    float breath_gain = 1.0f;         // Multiplier on breath noise level [0..2]
    float sub_level = 0.25f;          // -1 octave sub-sine level [0..2]
    float drone_hz = 0.0f;            // Optional Sa tonic drone frequency (0 = off)
    float drone_level = 0.0f;         // Tonic drone level [0..1]
    float drone_ratio = 1.5f;         // Companion drone ratio (1.5 = Sa/Pa fifth, 4/3 = Sa/Ma fourth)

    // Percussion voice tuning.
    float kick_freq_hz = 48.0f;       // Kick base pitch [25..120]
    float kick_decay_ms = 140.0f;     // Kick amp decay tau [30..600]
    float snare_freq_hz = 185.0f;     // Snare primary body pitch [100..400]
    float snare_decay_ms = 75.0f;     // Snare noise decay tau [20..400]
    float hat_decay_ms = 38.0f;       // Hi-hat base decay tau [10..200]

    // Mix levels & runtime mute states.
    float perc_level = 1.0f;
    float tonal_level = 1.0f;
    bool bypass = false;
    BypassMode bypass_mode = BypassMode::Dry;
    bool perc_mute = false;
    bool tonal_mute = false;
};

inline void flush_denormal(float& v) noexcept {
    if (std::abs(v) < kDenormalThreshold) {
        v = 0.0f;
    }
}

inline float sanitize_finite(float x, uint64_t& non_finite_count) noexcept {
    if (!std::isfinite(x)) {
        ++non_finite_count;
        return 0.0f;
    }
    return x;
}

inline float clampf(float x, float lo, float hi) noexcept {
    return std::clamp(x, lo, hi);
}

inline float db_to_lin(float db) noexcept {
    return std::pow(10.0f, db * 0.05f);
}

inline float lin_to_db(float lin) noexcept {
    return 20.0f * std::log10(std::max(lin, 1e-12f));
}

inline uint32_t xorshift32(uint32_t& state) noexcept {
    uint32_t x = (state != 0u) ? state : 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x;
    return x;
}

inline float next_bipolar_noise(uint32_t& state) noexcept {
    // Convert top 24 bits to [-1.0f, 1.0f) deterministically without branching.
    const uint32_t r = xorshift32(state) >> 8;
    return static_cast<float>(r) * (2.0f / 16777216.0f) - 1.0f;
}

}  // namespace vt
