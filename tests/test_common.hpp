#pragma once

#include "dsp/types.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace vt_test {

struct TestContext {
    int failures = 0;
    int checks = 0;
};

inline TestContext& global_ctx() {
    static TestContext ctx;
    return ctx;
}

#define VT_CHECK(cond)                                                                      \
    do {                                                                                    \
        ++vt_test::global_ctx().checks;                                                     \
        if (!(cond)) {                                                                      \
            ++vt_test::global_ctx().failures;                                               \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                                   \
    } while (0)

#define VT_CHECK_MSG(cond, fmt, ...)                                                        \
    do {                                                                                    \
        ++vt_test::global_ctx().checks;                                                     \
        if (!(cond)) {                                                                      \
            ++vt_test::global_ctx().failures;                                               \
            std::fprintf(stderr, "FAIL [%s:%d]: %s — " fmt "\n",                            \
                         __FILE__, __LINE__, #cond, ##__VA_ARGS__);                         \
        }                                                                                   \
    } while (0)

inline int finish_tests(const char* suite_name) {
    const auto& ctx = global_ctx();
    if (ctx.failures == 0) {
        std::printf("PASS %s (%d checks)\n", suite_name, ctx.checks);
        return 0;
    }
    std::fprintf(stderr, "FAIL %s (%d/%d checks failed)\n",
                 suite_name, ctx.failures, ctx.checks);
    return 1;
}

struct SimpleBiquad {
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
    float a1 = 0.0f, a2 = 0.0f;
    float x1 = 0.0f, x2 = 0.0f;
    float y1 = 0.0f, y2 = 0.0f;

    void set_bpf(float fc, float q, float fs) {
        const float w0 = vt::kTwoPi * vt::clampf(fc, 20.0f, 0.45f * fs) / fs;
        const float cos_w0 = std::cos(w0);
        const float alpha = std::sin(w0) / (2.0f * std::max(0.5f, q));
        const float a0_inv = 1.0f / (1.0f + alpha);
        b0 = alpha * a0_inv;
        b1 = 0.0f;
        b2 = -alpha * a0_inv;
        a1 = (-2.0f * cos_w0) * a0_inv;
        a2 = (1.0f - alpha) * a0_inv;
    }

    void set_hpf(float fc, float fs) {
        const float w0 = vt::kTwoPi * vt::clampf(fc, 20.0f, 0.45f * fs) / fs;
        const float cos_w0 = std::cos(w0);
        const float alpha = std::sin(w0) * 0.70710678f;
        const float a0_inv = 1.0f / (1.0f + alpha);
        b0 = ((1.0f + cos_w0) * 0.5f) * a0_inv;
        b1 = (-(1.0f + cos_w0)) * a0_inv;
        b2 = b0;
        a1 = (-2.0f * cos_w0) * a0_inv;
        a2 = (1.0f - alpha) * a0_inv;
    }

    float process(float x) {
        const float y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1;
        x1 = x;
        y2 = y1;
        y1 = y;
        return y;
    }
};

// Generates a synthetic 90 Hz damped kick plosive burst starting at sample `onset`.
inline void add_kick_burst(std::vector<float>& buf, size_t onset, float fs, float amp = 0.65f) {
    const size_t len = static_cast<size_t>(0.22f * fs);
    for (size_t i = 0; i < len && onset + i < buf.size(); ++i) {
        const float t = static_cast<float>(i) / fs;
        // Brief 0.25 ms lip-plosive edge + 90 Hz damped sinusoid.
        const float attack = std::min(1.0f, t / 0.00025f);
        const float env = std::exp(-t / 0.065f);
        const float body = std::cos(vt::kTwoPi * 90.0f * t);
        const float click = 0.20f * std::exp(-t / 0.0012f);
        buf[onset + i] += amp * attack * (env * body + click);
    }
}

// Generates a synthetic snare burst (dual body + broadband noise) starting at `onset`.
inline void add_snare_burst(std::vector<float>& buf, size_t onset, float fs,
                            float amp = 0.60f, uint32_t seed = 0x13579BDFu) {
    const size_t len = static_cast<size_t>(0.18f * fs);
    uint32_t rng = seed;
    SimpleBiquad noise_bpf;
    noise_bpf.set_bpf(2200.0f, 0.9f, fs);
    for (size_t i = 0; i < len && onset + i < buf.size(); ++i) {
        const float t = static_cast<float>(i) / fs;
        const float attack = std::min(1.0f, t / 0.0003f);
        const float body = (0.55f * std::sin(vt::kTwoPi * 190.0f * t) +
                            0.35f * std::sin(vt::kTwoPi * 330.0f * t)) *
                           std::exp(-t / 0.035f);
        const float n = noise_bpf.process(vt::next_bipolar_noise(rng)) * std::exp(-t / 0.065f);
        buf[onset + i] += amp * attack * (0.45f * body + 0.95f * n);
    }
}

// Generates a synthetic 7 kHz+ fricative hi-hat burst starting at `onset`.
inline void add_hihat_burst(std::vector<float>& buf, size_t onset, float fs,
                            float amp = 0.55f, uint32_t seed = 0x2468ACE0u) {
    const size_t len = static_cast<size_t>(0.12f * fs);
    uint32_t rng = seed;
    SimpleBiquad hpf;
    hpf.set_hpf(7000.0f, fs);
    for (size_t i = 0; i < len && onset + i < buf.size(); ++i) {
        const float t = static_cast<float>(i) / fs;
        const float attack = std::min(1.0f, t / 0.0002f);
        const float env = std::exp(-t / 0.028f);
        const float n = hpf.process(vt::next_bipolar_noise(rng));
        buf[onset + i] += amp * attack * env * n * 1.4f;
    }
}

// Synthesizes a realistic bandlimited harmonic vocal signal with F1/F2 vowel formants.
struct VocalFormantGenerator {
    float phase = 0.0f;
    SimpleBiquad f1_bpf;
    SimpleBiquad f2_bpf;
    float cur_f1 = 500.0f;
    float cur_f2 = 1500.0f;

    void configure_vowel(float f1_hz, float f2_hz, float fs) {
        cur_f1 = f1_hz;
        cur_f2 = f2_hz;
        f1_bpf.set_bpf(f1_hz, 5.5f, fs);
        f2_bpf.set_bpf(f2_hz, 7.0f, fs);
    }

    float step(float f0_hz, float env, float fs, float f1_gain = 0.85f, float f2_gain = 0.55f) {
        phase += f0_hz / fs;
        if (phase >= 1.0f) {
            phase -= 1.0f;
        }
        // Bandlimited PolyBLEP-like glottal pulse (full harmonic spectrum up to Nyquist, no step discontinuity).
        // Use additive harmonics up to min(64, nyquist/f0) with smooth 1/h rolloff.
        float exc = 0.0f;
        const int max_h = std::min(64, static_cast<int>(0.42f * fs / std::max(50.0f, f0_hz)));
        for (int h = 1; h <= max_h; ++h) {
            const float hf = static_cast<float>(h);
            exc += std::sin(vt::kTwoPi * hf * phase) / hf;
        }
        exc *= 0.55f;
        const float fund = std::sin(vt::kTwoPi * phase);
        const float y1 = f1_bpf.process(exc);
        const float y2 = f2_bpf.process(exc);
        return env * (0.35f * fund + f1_gain * y1 + f2_gain * y2);
    }
};

// Offline normalized autocorrelation pitch estimator for verifying synthesized output fundamental.
inline float estimate_output_f0_hz(const float* samples, size_t count, float fs,
                                   float f_min = 65.0f, float f_max = 600.0f) {
    const int tau_min = std::max(4, static_cast<int>(std::floor(fs / f_max)));
    const int tau_max = std::min(static_cast<int>(count) / 2 - 2,
                                 static_cast<int>(std::ceil(fs / f_min)));
    if (tau_max <= tau_min) {
        return 0.0f;
    }

    // Compute normalized squared difference (SDF) across the slice.
    std::vector<float> sdf(static_cast<size_t>(tau_max + 1), 1.0f);
    const size_t n = count - static_cast<size_t>(tau_max);
    for (int tau = tau_min; tau <= tau_max; ++tau) {
        double diff_sq = 0.0;
        double e0 = 0.0;
        double e1 = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double a = samples[i];
            const double b = samples[i + static_cast<size_t>(tau)];
            const double d = a - b;
            diff_sq += d * d;
            e0 += a * a;
            e1 += b * b;
        }
        const double denom = e0 + e1;
        sdf[static_cast<size_t>(tau)] = (denom > 1e-12) ? static_cast<float>(diff_sq / denom) : 1.0f;
    }

    // Find first true fundamental dip below 0.04 (avoids locking on strong F1 harmonic ripples),
    // falling back to < 0.20, then global minimum.
    int best_tau = tau_min;
    float best_val = sdf[static_cast<size_t>(tau_min)];
    bool found = false;
    for (float thresh : {0.04f, 0.20f}) {
        for (int tau = tau_min; tau <= tau_max; ++tau) {
            if (sdf[static_cast<size_t>(tau)] < thresh) {
                while (tau + 1 <= tau_max && sdf[static_cast<size_t>(tau + 1)] < sdf[static_cast<size_t>(tau)]) {
                    ++tau;
                }
                best_tau = tau;
                best_val = sdf[static_cast<size_t>(tau)];
                found = true;
                break;
            }
        }
        if (found) {
            break;
        }
    }
    if (!found) {
        for (int tau = tau_min + 1; tau <= tau_max; ++tau) {
            if (sdf[static_cast<size_t>(tau)] < best_val) {
                best_val = sdf[static_cast<size_t>(tau)];
                best_tau = tau;
            }
        }
    }

    // Parabolic refinement.
    float tau_f = static_cast<float>(best_tau);
    if (best_tau > tau_min && best_tau < tau_max) {
        const float y0 = sdf[static_cast<size_t>(best_tau - 1)];
        const float y1 = sdf[static_cast<size_t>(best_tau)];
        const float y2 = sdf[static_cast<size_t>(best_tau + 1)];
        const float denom = 2.0f * (y0 - 2.0f * y1 + y2);
        if (std::abs(denom) > 1e-12f) {
            tau_f += vt::clampf((y0 - y2) / denom, -0.5f, 0.5f);
        }
    }
    return fs / tau_f;
}

inline float compute_rms(const float* samples, size_t count) {
    if (count == 0) {
        return 0.0f;
    }
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const double v = samples[i];
        sum += v * v;
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(count)));
}

inline float compute_stereo_rms(const std::vector<float>& stereo, size_t start_frame, size_t num_frames) {
    if (num_frames == 0) {
        return 0.0f;
    }
    double sum = 0.0;
    for (size_t i = 0; i < num_frames; ++i) {
        const size_t idx = (start_frame + i) * 2;
        const double l = stereo[idx];
        const double r = stereo[idx + 1];
        sum += 0.5 * (l * l + r * r);
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(num_frames)));
}

}  // namespace vt_test
