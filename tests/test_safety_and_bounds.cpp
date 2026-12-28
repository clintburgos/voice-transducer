#include "test_common.hpp"
#include "dsp/safety_mixer.hpp"
#include "dsp/transducer_engine.hpp"

#include <cmath>
#include <limits>
#include <vector>

namespace {

float eval_fresh_limiter(float x) {
    vt::SafetyMixer mixer;
    // With reset state (x_prev=0, y_prev=0), DC blocker output on sample 0 equals x exactly.
    const vt::StereoSample s = mixer.process_sample(vt::StereoSample{x, -x}, vt::StereoSample{0.0f, 0.0f});
    VT_CHECK(std::abs(s.l + s.r) < 1e-6f);
    return s.l;
}

void test_safety_mixer_c1_knee_and_bounds() {
    constexpr float kKnee = 0.85f;
    constexpr float h = 1e-4f;

    const float y_at = eval_fresh_limiter(kKnee);
    const float y_left = eval_fresh_limiter(kKnee - h);
    const float y_right = eval_fresh_limiter(kKnee + h);

    const float slope_left = (y_at - y_left) / h;
    const float slope_right = (y_right - y_at) / h;

    VT_CHECK_MSG(std::abs(y_at - kKnee) < 1e-6f, "Expected f(0.85)=0.85, got %.6f", y_at);
    VT_CHECK_MSG(std::abs(slope_left - 1.0f) < 1e-3f, "Left slope %.5f != 1.0", slope_left);
    VT_CHECK_MSG(std::abs(slope_right - 1.0f) < 1e-3f, "Right slope %.5f != 1.0", slope_right);

    // Extreme overdrive (+/- 50.0f)
    vt::SafetyMixer mixer;
    for (int i = 0; i < 200; ++i) {
        const float drive = (i % 2 == 0) ? 50.0f : -50.0f;
        const vt::StereoSample s = mixer.process_sample(vt::StereoSample{drive, -drive},
                                                        vt::StereoSample{drive * 0.5f, drive * 0.5f},
                                                        drive, 0.5f);
        VT_CHECK(std::isfinite(s.l) && std::isfinite(s.r));
        VT_CHECK(s.l >= -1.0f && s.l <= 1.0f);
        VT_CHECK(s.r >= -1.0f && s.r <= 1.0f);
    }
    VT_CHECK(mixer.metrics().clipped_count > 0);
    VT_CHECK(mixer.metrics().peak_abs <= 1.0f);
}

void test_safety_mixer_dc_decay_and_nan_recovery() {
    vt::SafetyMixer mixer;

    // 1. DC step decay
    float first_out = 0.0f;
    float last_out = 0.0f;
    for (int i = 0; i < 72000; ++i) {
        const vt::StereoSample s = mixer.process_sample(vt::StereoSample{0.5f, -0.5f},
                                                        vt::StereoSample{0.0f, 0.0f});
        VT_CHECK(std::isfinite(s.l) && std::isfinite(s.r));
        VT_CHECK(s.l >= -1.0f && s.l <= 1.0f);
        VT_CHECK(s.r >= -1.0f && s.r <= 1.0f);
        if (i == 0) {
            first_out = s.l;
        }
        last_out = s.l;
    }
    VT_CHECK_MSG(std::abs(first_out - 0.5f) < 1e-4f, "Unexpected initial DC step output %.5f", first_out);
    VT_CHECK_MSG(std::abs(last_out) < 0.01f, "DC blocker failed to decay step (last=%.5f)", last_out);

    // 2. NaN / +Inf / -Inf injections & immediate recovery
    mixer.reset();
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    const vt::StereoSample s1 = mixer.process_sample(vt::StereoSample{qnan, pinf},
                                                     vt::StereoSample{ninf, 0.25f},
                                                     qnan, pinf);
    VT_CHECK(std::isfinite(s1.l) && std::isfinite(s1.r));
    VT_CHECK(s1.l >= -1.0f && s1.l <= 1.0f);
    VT_CHECK(s1.r >= -1.0f && s1.r <= 1.0f);
    VT_CHECK(mixer.metrics().non_finite_count >= 5);

    // Next sample is completely clean: must recover immediately with non-zero output.
    const vt::StereoSample s2 = mixer.process_sample(vt::StereoSample{0.35f, -0.35f},
                                                     vt::StereoSample{0.10f, 0.10f});
    VT_CHECK(std::isfinite(s2.l) && std::isfinite(s2.r));
    VT_CHECK_MSG(std::abs(s2.l) > 0.20f && std::abs(s2.r) > 0.15f,
                 "SafetyMixer stayed poisoned after NaN/Inf (l=%.4f, r=%.4f)", s2.l, s2.r);
}

void test_engine_simultaneous_overdrive_dc_and_nan_recovery() {
    constexpr float fs = 48000.0f;
    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.20f});

    vt_test::VocalFormantGenerator gen;
    gen.configure_vowel(520.0f, 1450.0f, fs);

    auto check_sample = [&](float x) {
        const vt::StereoSample s = engine.process_sample(x);
        VT_CHECK_MSG(std::isfinite(s.l) && std::isfinite(s.r), "Engine produced non-finite output");
        VT_CHECK_MSG(s.l >= -1.0f && s.l <= 1.0f && s.r >= -1.0f && s.r <= 1.0f,
                     "Engine output out of [-1, 1]: (%.5f, %.5f)", s.l, s.r);
        return s;
    };

    // Phase 1: Simultaneous + alternating percussive & tonal inputs with extreme overdrive (+/- 50.0) & DC offset.
    std::vector<float> extreme(static_cast<size_t>(1.0f * fs), 0.0f);
    for (size_t i = 0; i < extreme.size(); ++i) {
        const float env = (i < extreme.size() / 2) ? 0.5f : 25.0f;
        const float dc = (i >= extreme.size() / 3) ? 1.5f : 0.0f;
        extreme[i] = gen.step(160.0f, env, fs) + dc;
    }
    vt_test::add_kick_burst(extreme, static_cast<size_t>(0.10f * fs), fs, 12.0f);
    vt_test::add_snare_burst(extreme, static_cast<size_t>(0.40f * fs), fs, 50.0f);
    vt_test::add_hihat_burst(extreme, static_cast<size_t>(0.70f * fs), fs, 50.0f);

    for (size_t i = 0; i < extreme.size(); ++i) {
        (void)check_sample(extreme[i]);
    }

    // Phase 2: Burst of NaN / +Inf / -Inf samples
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    for (int i = 0; i < 64; ++i) {
        const float bad = (i % 3 == 0) ? qnan : ((i % 3 == 1) ? pinf : ninf);
        (void)check_sample(bad);
    }

    // Phase 3: Prompt recovery on healthy tonal + percussive signals
    // First 160 ms tonal vowel, then 600 ms breath pause so slow RMS settles from +/- 50.0 overdrive,
    // then 180 ms normal-level (0.70) kick burst.
    std::vector<float> recovery(static_cast<size_t>(0.94f * fs), 0.0f);
    const size_t ramp = static_cast<size_t>(0.010f * fs);
    const size_t tonal_end = static_cast<size_t>(0.16f * fs);
    const size_t kick_onset = static_cast<size_t>(0.76f * fs);
    for (size_t i = 0; i < tonal_end; ++i) {
        const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / static_cast<float>(ramp));
        recovery[i] = gen.step(180.0f, env, fs);
    }
    vt_test::add_kick_burst(recovery, kick_onset, fs, 0.70f);

    std::vector<float> rec_out_l(recovery.size(), 0.0f);
    bool kick_recovered = false;
    for (size_t i = 0; i < recovery.size(); ++i) {
        const vt::StereoSample s = check_sample(recovery[i]);
        rec_out_l[i] = s.l;
        if (i >= kick_onset && engine.last_percussion().triggered) {
            kick_recovered = true;
        }
    }

    const float tonal_rms = vt_test::compute_rms(&rec_out_l[static_cast<size_t>(0.04f * fs)],
                                                 static_cast<size_t>(0.08f * fs));
    const float kick_rms = vt_test::compute_rms(&rec_out_l[kick_onset + static_cast<size_t>(0.005f * fs)],
                                                static_cast<size_t>(0.08f * fs));

    std::printf("  [Recovery] tonal_rms=%.4f, kick_rms=%.4f, kick_trig=%d, peak=%.4f\n",
                tonal_rms, kick_rms, kick_recovered ? 1 : 0, engine.safety_metrics().peak_abs);

    VT_CHECK_MSG(tonal_rms > 0.03f, "Tonal path failed to recover cleanly after NaN/Inf (rms=%.5f)", tonal_rms);
    VT_CHECK_MSG(kick_recovered && kick_rms > 0.05f, "Percussion path failed to recover after NaN/Inf");
    VT_CHECK(engine.safety_metrics().peak_abs <= 1.0f);
}

}  // namespace

int main() {
    test_safety_mixer_c1_knee_and_bounds();
    test_safety_mixer_dc_decay_and_nan_recovery();
    test_engine_simultaneous_overdrive_dc_and_nan_recovery();
    return vt_test::finish_tests("test_safety_and_bounds");
}
