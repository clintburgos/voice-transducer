#include "test_common.hpp"
#include "dsp/transducer_engine.hpp"

#include <cmath>
#include <vector>

namespace {

float rel_err(float actual, float expected) {
    return std::abs(actual - expected) / std::max(1e-6f, expected);
}

// Measures DFT magnitude at target frequency (used alongside SDF so TonalSynth's 0.5*f0 sub-sine
// does not mask verification of the primary f0 harmonic in the synthesized output).
float goertzel_mag(const float* x, size_t n, float freq_hz, float fs) {
    const float w = vt::kTwoPi * freq_hz / fs;
    const float coeff = 2.0f * std::cos(w);
    double s1 = 0.0;
    double s2 = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double s0 = x[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double real = s1 - s2 * std::cos(w);
    const double imag = s2 * std::sin(w);
    return static_cast<float>(std::sqrt(real * real + imag * imag) / static_cast<double>(n));
}

void test_pitch_onset_steps_and_output_fundamental() {
    constexpr float fs = 48000.0f;
    // 50 ms silence, then 81 Hz (350 ms), then glide/step to 220 Hz (350 ms), then 330 Hz (350 ms).
    const size_t n_sil = static_cast<size_t>(0.05f * fs);
    const size_t n_seg = static_cast<size_t>(0.35f * fs);
    const size_t total = n_sil + 3 * n_seg;

    std::vector<float> input(total, 0.0f);
    vt_test::VocalFormantGenerator gen;
    gen.configure_vowel(500.0f, 1450.0f, fs);

    const size_t ramp_samples = static_cast<size_t>(0.010f * fs);  // 10 ms onset ramp
    for (size_t i = n_sil; i < total; ++i) {
        const size_t rel = i - n_sil;
        float env = 0.45f;
        if (rel < ramp_samples) {
            env *= static_cast<float>(rel) / static_cast<float>(ramp_samples);
        }
        float f0 = 81.0f;
        if (rel >= n_seg && rel < 2 * n_seg) {
            // Smooth 15 ms glide from 81 -> 220 Hz, then steady 220 Hz.
            const size_t srel = rel - n_seg;
            const float g = std::min(1.0f, static_cast<float>(srel) / (0.015f * fs));
            f0 = 81.0f + g * (220.0f - 81.0f);
        } else if (rel >= 2 * n_seg) {
            // Smooth 15 ms glide from 220 -> 330 Hz, then steady 330 Hz.
            const size_t srel = rel - 2 * n_seg;
            const float g = std::min(1.0f, static_cast<float>(srel) / (0.015f * fs));
            f0 = 220.0f + g * (330.0f - 220.0f);
        }
        input[i] = gen.step(f0, env, fs);
    }

    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    std::vector<float> out_mono(total, 0.0f);
    int perc_triggers = 0;
    int first_accurate_lock_sample = -1;

    float f0_at_81 = 0.0f;
    float f0_at_220 = 0.0f;
    float f0_at_330 = 0.0f;

    const size_t seg1_eval = n_sil + static_cast<size_t>(0.25f * fs);
    const size_t seg2_eval = n_sil + n_seg + static_cast<size_t>(0.25f * fs);
    const size_t seg3_eval = n_sil + 2 * n_seg + static_cast<size_t>(0.25f * fs);

    for (size_t i = 0; i < total; ++i) {
        const vt::StereoSample s = engine.process_sample(input[i]);
        out_mono[i] = 0.5f * (s.l + s.r);

        const auto& pf = engine.last_percussion();
        const auto& tf = engine.last_tonal();
        if (pf.triggered) {
            ++perc_triggers;
        }

        if (i >= n_sil && i < n_sil + n_seg) {
            if (first_accurate_lock_sample < 0 && tf.voiced && rel_err(tf.f0_hz, 81.0f) < 0.03f) {
                first_accurate_lock_sample = static_cast<int>(i - n_sil);
            }
        }
        if (i == seg1_eval) {
            f0_at_81 = tf.f0_hz;
        } else if (i == seg2_eval) {
            f0_at_220 = tf.f0_hz;
        } else if (i == seg3_eval) {
            f0_at_330 = tf.f0_hz;
        }
    }

    const float lock_ms = (first_accurate_lock_sample >= 0)
                              ? (1000.0f * static_cast<float>(first_accurate_lock_sample) / fs)
                              : 999.0f;

    // Verify synthesized output waveform fundamental in steady-state windows.
    const size_t win = static_cast<size_t>(0.08f * fs);
    const float out_f0_81 = vt_test::estimate_output_f0_hz(&out_mono[seg1_eval], win, fs, 65.0f, 500.0f);
    const float out_f0_220 = vt_test::estimate_output_f0_hz(&out_mono[seg2_eval], win, fs, 130.0f, 500.0f);
    const float out_f0_330 = vt_test::estimate_output_f0_hz(&out_mono[seg3_eval], win, fs, 180.0f, 500.0f);
    const float mag_220 = goertzel_mag(&out_mono[seg2_eval], win, 220.0f, fs);
    const float mag_220_off = goertzel_mag(&out_mono[seg2_eval], win, 175.0f, fs);

    std::printf("  [Pitch] 81Hz lock=%.2f ms, tracked=(%.2f, %.2f, %.2f) Hz, out_f0=(%.2f, %.2f, %.2f) Hz, perc=%d\n",
                lock_ms, f0_at_81, f0_at_220, f0_at_330, out_f0_81, out_f0_220, out_f0_330, perc_triggers);

    VT_CHECK_MSG(perc_triggers == 0, "Smooth tonal onset/glide/steps triggered %d spurious percussion hits", perc_triggers);
    VT_CHECK_MSG(first_accurate_lock_sample >= 0 && lock_ms < 20.0f,
                 "81 Hz pitch lock latency %.2f ms >= 20 ms", lock_ms);
    VT_CHECK_MSG(rel_err(f0_at_81, 81.0f) < 0.03f, "81 Hz tracked error %.2f%%", rel_err(f0_at_81, 81.0f) * 100.0f);
    VT_CHECK_MSG(rel_err(f0_at_220, 220.0f) < 0.03f, "220 Hz tracked error %.2f%%", rel_err(f0_at_220, 220.0f) * 100.0f);
    VT_CHECK_MSG(rel_err(f0_at_330, 330.0f) < 0.03f, "330 Hz tracked error %.2f%%", rel_err(f0_at_330, 330.0f) * 100.0f);

    VT_CHECK_MSG(rel_err(out_f0_81, 81.0f) < 0.03f, "81 Hz output synth fundamental %.2f Hz", out_f0_81);
    VT_CHECK_MSG(rel_err(out_f0_220, 220.0f) < 0.03f && mag_220 > 4.0f * mag_220_off,
                 "220 Hz output synth fundamental %.2f Hz", out_f0_220);
    VT_CHECK_MSG(rel_err(out_f0_330, 330.0f) < 0.03f, "330 Hz output synth fundamental %.2f Hz", out_f0_330);
}

void test_vibrato_and_no_percussion_triggers() {
    constexpr float fs = 48000.0f;
    constexpr size_t total = static_cast<size_t>(0.80f * fs);
    const size_t ramp = static_cast<size_t>(0.010f * fs);

    vt_test::VocalFormantGenerator gen;
    gen.configure_vowel(520.0f, 1450.0f, fs);

    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    int perc_triggers = 0;
    float min_f0 = 1e9f;
    float max_f0 = 0.0f;

    for (size_t i = 0; i < total; ++i) {
        const float t = static_cast<float>(i) / fs;
        const float env = 0.40f * std::min(1.0f, static_cast<float>(i) / static_cast<float>(ramp));
        const float f0_in = 220.0f + 8.0f * std::sin(vt::kTwoPi * 5.5f * t);
        const float x = gen.step(f0_in, env, fs);
        (void)engine.process_sample(x);

        if (engine.last_percussion().triggered) {
            std::printf("  [Vibrato] spurious perc trigger at sample %zu (%.2f ms), drum=%d\n",
                        i, 1000.0f * static_cast<float>(i) / fs, static_cast<int>(engine.last_percussion().drum));
            ++perc_triggers;
        }
        if (i > static_cast<size_t>(0.10f * fs)) {
            const auto& tf = engine.last_tonal();
            VT_CHECK(tf.voiced);
            min_f0 = std::min(min_f0, tf.f0_hz);
            max_f0 = std::max(max_f0, tf.f0_hz);
            VT_CHECK_MSG(rel_err(tf.f0_hz, f0_in) < 0.035f,
                         "Vibrato pitch error at sample %zu: in=%.2f tracked=%.2f", i, f0_in, tf.f0_hz);
        }
    }

    VT_CHECK_MSG(perc_triggers == 0, "Vibrato triggered %d spurious percussion hits", perc_triggers);
    VT_CHECK_MSG(max_f0 - min_f0 > 10.0f, "Vibrato excursion not tracked (min=%.2f, max=%.2f)", min_f0, max_f0);
}

void test_vowel_formants_and_no_f1_false_lock() {
    constexpr float fs = 48000.0f;
    constexpr size_t seg_len = static_cast<size_t>(0.35f * fs);
    const size_t ramp = static_cast<size_t>(0.010f * fs);

    struct VowelSpec {
        const char* name;
        float f1;
        float f2;
        float f1_gain;
        float f2_gain;
    };
    const VowelSpec vowels[3] = {
        {"oo", 300.0f, 820.0f, 0.90f, 0.45f},
        {"ah", 730.0f, 1180.0f, 1.35f, 0.65f},  // Strong F1 near 730 Hz!
        {"ee", 270.0f, 2290.0f, 0.85f, 0.85f},
    };

    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    vt_test::VocalFormantGenerator gen;
    constexpr float f0_in = 125.0f;

    float avg_f1[3] = {0.0f, 0.0f, 0.0f};
    float avg_f2[3] = {0.0f, 0.0f, 0.0f};
    int perc_triggers = 0;

    for (int v = 0; v < 3; ++v) {
        if (v == 0) {
            gen.configure_vowel(vowels[v].f1, vowels[v].f2, fs);
        }
        double sum_f1 = 0.0;
        double sum_f2 = 0.0;
        int count = 0;

        const float prev_f1 = (v > 0) ? vowels[v - 1].f1 : vowels[v].f1;
        const float prev_f2 = (v > 0) ? vowels[v - 1].f2 : vowels[v].f2;
        const size_t xfade = static_cast<size_t>(0.025f * fs);

        for (size_t i = 0; i < seg_len; ++i) {
            if (v > 0 && i < xfade && (i % 8 == 0)) {
                const float t = static_cast<float>(i + 1) / static_cast<float>(xfade);
                gen.configure_vowel(prev_f1 + t * (vowels[v].f1 - prev_f1),
                                    prev_f2 + t * (vowels[v].f2 - prev_f2),
                                    fs);
            } else if (v > 0 && i == xfade) {
                gen.configure_vowel(vowels[v].f1, vowels[v].f2, fs);
            }
            float env = 0.45f;
            if (v == 0 && i < ramp) {
                env *= static_cast<float>(i) / static_cast<float>(ramp);
            }
            const float x = gen.step(f0_in, env, fs, vowels[v].f1_gain, vowels[v].f2_gain);
            (void)engine.process_sample(x);

            if (engine.last_percussion().triggered) {
                std::printf("  [Vowel '%s'] spurious perc trigger at i=%zu (%.2f ms), drum=%d\n",
                            vowels[v].name, i, 1000.0f * static_cast<float>(i) / fs,
                            static_cast<int>(engine.last_percussion().drum));
                ++perc_triggers;
            }
            const auto& tf = engine.last_tonal();
            if (i > static_cast<size_t>(0.08f * fs)) {
                VT_CHECK(tf.voiced);
                // Must NEVER false-lock onto F1 (~730 Hz on /a/) or an octave harmonic!
                VT_CHECK_MSG(rel_err(tf.f0_hz, f0_in) < 0.03f,
                             "Vowel '%s' f0 mis-tracked (expected %.1f, got %.1f)",
                             vowels[v].name, f0_in, tf.f0_hz);
                sum_f1 += tf.f1_hz;
                sum_f2 += tf.f2_hz;
                ++count;
            }
        }
        avg_f1[v] = static_cast<float>(sum_f1 / std::max(1, count));
        avg_f2[v] = static_cast<float>(sum_f2 / std::max(1, count));
        std::printf("  [Vowel '%s'] tracked F1=%.1f Hz, F2=%.1f Hz\n",
                    vowels[v].name, avg_f1[v], avg_f2[v]);
    }

    VT_CHECK_MSG(perc_triggers == 0, "Vowel sequence caused %d spurious percussion triggers", perc_triggers);
    // Directional F1/F2 checks across "oo" -> "ah" -> "ee".
    VT_CHECK_MSG(avg_f1[1] > avg_f1[0] + 40.0f, "Expected F1(ah) > F1(oo): %.1f vs %.1f", avg_f1[1], avg_f1[0]);
    VT_CHECK_MSG(avg_f1[1] > avg_f1[2] + 40.0f, "Expected F1(ah) > F1(ee): %.1f vs %.1f", avg_f1[1], avg_f1[2]);
    VT_CHECK_MSG(avg_f2[1] > avg_f2[0] + 40.0f, "Expected F2(ah) > F2(oo): %.1f vs %.1f", avg_f2[1], avg_f2[0]);
    VT_CHECK_MSG(avg_f2[2] > avg_f2[1] + 250.0f, "Expected F2(ee) > F2(ah): %.1f vs %.1f", avg_f2[2], avg_f2[1]);
}

void test_envelope_correlation() {
    constexpr float fs = 48000.0f;
    constexpr size_t total = static_cast<size_t>(0.90f * fs);
    const size_t ramp = static_cast<size_t>(0.015f * fs);

    vt_test::VocalFormantGenerator gen;
    gen.configure_vowel(520.0f, 1450.0f, fs);

    std::vector<float> in_buf(total, 0.0f);
    std::vector<float> out_mono(total, 0.0f);

    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    for (size_t i = 0; i < total; ++i) {
        // Three dynamic levels: soft (0.12) -> loud (0.60) -> soft (0.12)
        float target_env = 0.12f;
        if (i >= static_cast<size_t>(0.30f * fs) && i < static_cast<size_t>(0.60f * fs)) {
            target_env = 0.60f;
        }
        const float start_ramp = std::min(1.0f, static_cast<float>(i) / static_cast<float>(ramp));
        in_buf[i] = gen.step(180.0f, target_env * start_ramp, fs);
        const vt::StereoSample s = engine.process_sample(in_buf[i]);
        out_mono[i] = 0.5f * (s.l + s.r);
    }

    const size_t win = static_cast<size_t>(0.15f * fs);
    const float in_rms_soft1 = vt_test::compute_rms(&in_buf[static_cast<size_t>(0.10f * fs)], win);
    const float in_rms_loud = vt_test::compute_rms(&in_buf[static_cast<size_t>(0.40f * fs)], win);
    const float in_rms_soft2 = vt_test::compute_rms(&in_buf[static_cast<size_t>(0.70f * fs)], win);

    const float out_rms_soft1 = vt_test::compute_rms(&out_mono[static_cast<size_t>(0.10f * fs)], win);
    const float out_rms_loud = vt_test::compute_rms(&out_mono[static_cast<size_t>(0.40f * fs)], win);
    const float out_rms_soft2 = vt_test::compute_rms(&out_mono[static_cast<size_t>(0.70f * fs)], win);

    std::printf("  [Envelope] in_rms=(%.3f, %.3f, %.3f), out_rms=(%.3f, %.3f, %.3f)\n",
                in_rms_soft1, in_rms_loud, in_rms_soft2,
                out_rms_soft1, out_rms_loud, out_rms_soft2);

    VT_CHECK(in_rms_loud > 3.0f * in_rms_soft1);
    VT_CHECK_MSG(out_rms_loud > 2.2f * out_rms_soft1,
                 "Output RMS did not follow dynamic swell (soft1=%.3f, loud=%.3f)", out_rms_soft1, out_rms_loud);
    VT_CHECK_MSG(out_rms_loud > 2.2f * out_rms_soft2,
                 "Output RMS did not follow dynamic release (soft2=%.3f, loud=%.3f)", out_rms_soft2, out_rms_loud);
}

}  // namespace

int main() {
    test_pitch_onset_steps_and_output_fundamental();
    test_vibrato_and_no_percussion_triggers();
    test_vowel_formants_and_no_f1_false_lock();
    test_envelope_correlation();
    return vt_test::finish_tests("test_tonal_path");
}
