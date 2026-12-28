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
    uint64_t non_finite_count = 0;
    uint64_t clipped_count = 0;
};

struct EngineConfig {
    float sample_rate = 48000.0f;
    float dry_mix = 0.0f;
};

struct StereoSample {
    float l = 0.0f;
    float r = 0.0f;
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
