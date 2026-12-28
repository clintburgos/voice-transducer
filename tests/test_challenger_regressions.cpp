#include "test_common.hpp"
#include "dsp/transducer_engine.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

// Regression 1: Percussion hits occurring shortly after (0-40 ms gap) or simultaneously with
// sustained vocal singing/humming must still trigger within < 15 ms instead of being masked by
// slow_ms_ (100 ms RMS decay).
void test_post_tonal_and_simultaneous_percussion_detection() {
    constexpr float fs = 48000.0f;

    // 1A. 220 Hz hum -> 10 ms silence -> Kick burst
    {
        vt::TransducerEngine eng;
        eng.configure(vt::EngineConfig{fs, 0.0f});
        for (size_t i = 0; i < static_cast<size_t>(0.22f * fs); ++i) {
            const float env = 0.35f * std::min(1.0f, static_cast<float>(i) / (0.010f * fs));
            (void)eng.process_sample(env * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / fs));
        }
        for (size_t i = 0; i < static_cast<size_t>(0.010f * fs); ++i) {
            (void)eng.process_sample(0.0f);
        }

        std::vector<float> kick(static_cast<size_t>(0.15f * fs), 0.0f);
        vt_test::add_kick_burst(kick, 0, fs, 0.70f);
        int trig = -1;
        vt::DrumClass drum = vt::DrumClass::None;
        for (size_t i = 0; i < kick.size(); ++i) {
            (void)eng.process_sample(kick[i]);
            if (eng.last_percussion().triggered && trig < 0) {
                trig = static_cast<int>(i);
                drum = eng.last_percussion().drum;
            }
        }
        const float lat_ms = (trig >= 0) ? (1000.0f * static_cast<float>(trig) / fs) : -1.0f;
        VT_CHECK_MSG(trig >= 0 && drum == vt::DrumClass::Kick && lat_ms < 15.0f,
                     "Kick after 220 Hz hum (10 ms gap) missed or misclassified (drum=%d, lat=%.2f ms)",
                     static_cast<int>(drum), lat_ms);
    }

    // 1B. 85 Hz hum -> 30 ms silence -> HiHat burst
    {
        vt::TransducerEngine eng;
        eng.configure(vt::EngineConfig{fs, 0.0f});
        for (size_t i = 0; i < static_cast<size_t>(0.18f * fs); ++i) {
            const float env = 0.35f * std::min(1.0f, static_cast<float>(i) / (0.010f * fs));
            (void)eng.process_sample(env * std::sin(vt::kTwoPi * 85.0f * static_cast<float>(i) / fs));
        }
        for (size_t i = 0; i < static_cast<size_t>(0.030f * fs); ++i) {
            (void)eng.process_sample(0.0f);
        }

        std::vector<float> hh(static_cast<size_t>(0.12f * fs), 0.0f);
        vt_test::add_hihat_burst(hh, 0, fs, 0.60f);
        int trig = -1;
        vt::DrumClass drum = vt::DrumClass::None;
        for (size_t i = 0; i < hh.size(); ++i) {
            (void)eng.process_sample(hh[i]);
            if (eng.last_percussion().triggered && trig < 0) {
                trig = static_cast<int>(i);
                drum = eng.last_percussion().drum;
            }
        }
        const float lat_ms = (trig >= 0) ? (1000.0f * static_cast<float>(trig) / fs) : -1.0f;
        VT_CHECK_MSG(trig >= 0 && drum == vt::DrumClass::HiHat && lat_ms < 15.0f,
                     "HiHat after 85 Hz hum (30 ms gap) missed or misclassified (drum=%d, lat=%.2f ms)",
                     static_cast<int>(drum), lat_ms);
    }

    // 1C. 240 Hz vowel -> 40 ms silence -> Snare burst
    {
        vt::TransducerEngine eng;
        eng.configure(vt::EngineConfig{fs, 0.0f});
        vt_test::VocalFormantGenerator gen;
        gen.configure_vowel(520.0f, 1450.0f, fs);
        for (size_t i = 0; i < static_cast<size_t>(0.20f * fs); ++i) {
            const float env = 0.35f * std::min(1.0f, static_cast<float>(i) / (0.010f * fs));
            (void)eng.process_sample(gen.step(240.0f, env, fs));
        }
        for (size_t i = 0; i < static_cast<size_t>(0.040f * fs); ++i) {
            (void)eng.process_sample(0.0f);
        }

        std::vector<float> sn(static_cast<size_t>(0.12f * fs), 0.0f);
        vt_test::add_snare_burst(sn, 0, fs, 0.65f);
        int trig = -1;
        vt::DrumClass drum = vt::DrumClass::None;
        for (size_t i = 0; i < sn.size(); ++i) {
            (void)eng.process_sample(sn[i]);
            if (eng.last_percussion().triggered && trig < 0) {
                trig = static_cast<int>(i);
                drum = eng.last_percussion().drum;
            }
        }
        const float lat_ms = (trig >= 0) ? (1000.0f * static_cast<float>(trig) / fs) : -1.0f;
        VT_CHECK_MSG(trig >= 0 && drum == vt::DrumClass::Snare && lat_ms < 15.0f,
                     "Snare after 240 Hz vowel (40 ms gap) missed or misclassified (drum=%d, lat=%.2f ms)",
                     static_cast<int>(drum), lat_ms);
    }

    // 1D. Simultaneous Snare burst layered over moderate 160 Hz vowel (amp=0.25)
    {
        vt::TransducerEngine eng;
        eng.configure(vt::EngineConfig{fs, 0.0f});
        vt_test::VocalFormantGenerator gen;
        gen.configure_vowel(500.0f, 1500.0f, fs);
        const size_t total = static_cast<size_t>(0.50f * fs);
        const size_t onset = static_cast<size_t>(0.25f * fs);
        std::vector<float> buf(total, 0.0f);
        for (size_t i = 0; i < total; ++i) {
            const float env = 0.25f * std::min(1.0f, static_cast<float>(i) / 480.0f);
            buf[i] = gen.step(160.0f, env, fs);
        }
        vt_test::add_snare_burst(buf, onset, fs, 0.65f);

        int trig = -1;
        vt::DrumClass drum = vt::DrumClass::None;
        for (size_t i = 0; i < total; ++i) {
            (void)eng.process_sample(buf[i]);
            if (i >= onset && eng.last_percussion().triggered && trig < 0) {
                trig = static_cast<int>(i - onset);
                drum = eng.last_percussion().drum;
            }
        }
        const float lat_ms = (trig >= 0) ? (1000.0f * static_cast<float>(trig) / fs) : -1.0f;
        VT_CHECK_MSG(trig >= 0 && lat_ms < 15.0f,
                     "Simultaneous Snare over 160 Hz vowel missed (drum=%d, lat=%.2f ms)",
                     static_cast<int>(drum), lat_ms);
    }
}

// Regression 2: 44.1 kHz pitch lock latency (< 20 ms) for 80 Hz and 110 Hz vowels.
void test_44100hz_pitch_lock_latency() {
    constexpr float sr = 44100.0f;
    for (float f0 : {80.0f, 110.0f}) {
        vt_test::VocalFormantGenerator gen;
        gen.configure_vowel(500.0f, 1450.0f, sr);
        vt::TransducerEngine eng;
        eng.configure(vt::EngineConfig{sr, 0.0f});
        for (size_t i = 0; i < static_cast<size_t>(0.05f * sr); ++i) {
            (void)eng.process_sample(0.0f);
        }
        int lock_i = -1;
        for (size_t i = 0; i < static_cast<size_t>(0.15f * sr); ++i) {
            const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / (0.010f * sr));
            (void)eng.process_sample(gen.step(f0, env, sr));
            const auto& tf = eng.last_tonal();
            if (lock_i < 0 && tf.voiced && std::abs(tf.f0_hz - f0) / f0 < 0.03f) {
                lock_i = static_cast<int>(i);
            }
        }
        const float lock_ms = (lock_i >= 0) ? (1000.0f * static_cast<float>(lock_i) / sr) : 999.0f;
        VT_CHECK_MSG(lock_i >= 0 && lock_ms < 20.0f,
                     "44100 Hz f0=%.1f Hz lock latency %.2f ms >= 20 ms", f0, lock_ms);
    }
}

// Regression 3: Steady 80 Hz multi-harmonic vowel with strong F1=500 Hz must not oscillate
// above 3% pitch error in steady state or trigger false percussion on 10 ms cosine onset.
void test_80hz_harmonic_vowel_steady_pitch_accuracy() {
    constexpr float fs = 48000.0f;
    vt::TransducerEngine eng;
    eng.configure(vt::EngineConfig{fs, 0.0f});
    for (size_t i = 0; i < static_cast<size_t>(0.05f * fs); ++i) {
        (void)eng.process_sample(0.0f);
    }

    int perc_cnt = 0;
    float max_rel_err = 0.0f;
    float worst_f0 = 80.0f;
    const size_t total = static_cast<size_t>(0.25f * fs);
    for (size_t i = 0; i < total; ++i) {
        const float t = static_cast<float>(i) / fs;
        const float env = (i < static_cast<size_t>(0.010f * fs))
                              ? 0.5f * (1.0f - std::cos(vt::kPi * static_cast<float>(i) / (0.010f * fs)))
                              : 1.0f;
        float sum_h = 0.0f;
        float norm = 0.0f;
        for (int h = 1; h <= 18; ++h) {
            const float fh = 80.0f * static_cast<float>(h);
            const float g1 = 1.0f / (1.0f + std::pow((fh - 500.0f) / 90.0f, 2.0f));
            const float g2 = 0.7f / (1.0f + std::pow((fh - 1500.0f) / 140.0f, 2.0f));
            const float w = (1.0f / std::sqrt(static_cast<float>(h))) * (0.25f + g1 + g2);
            sum_h += w * std::sin(vt::kTwoPi * fh * t);
            norm += w;
        }
        const float x = 0.35f * env * sum_h / (0.6f * norm);
        (void)eng.process_sample(x);
        if (eng.last_percussion().triggered) {
            ++perc_cnt;
        }
        if (i >= static_cast<size_t>(0.06f * fs) && eng.last_tonal().voiced) {
            const float err = std::abs(eng.last_tonal().f0_hz - 80.0f) / 80.0f;
            if (err > max_rel_err) {
                max_rel_err = err;
                worst_f0 = eng.last_tonal().f0_hz;
            }
        }
    }
    VT_CHECK_MSG(perc_cnt == 0, "10 ms cosine-ramped 80 Hz vowel caused %d spurious perc hits", perc_cnt);
    VT_CHECK_MSG(max_rel_err < 0.03f,
                 "Steady 80 Hz vowel steady-state pitch error %.2f%% (worst f0=%.2f Hz)",
                 max_rel_err * 100.0f, worst_f0);
}

// Regression 4: A 10 ms-ramped 85 Hz sung vowel occurring 10/20/40 ms after a Kick burst
// must trigger 0 spurious percussion hits and lock tonal voicing within < 20 ms.
void test_post_kick_vowel_no_spurious_percussion() {
    constexpr float fs = 48000.0f;
    for (float gap_ms : {10.0f, 20.0f, 40.0f}) {
        vt::TransducerEngine eng;
        eng.configure(vt::EngineConfig{fs, 0.0f});

        std::vector<float> kick(static_cast<size_t>(0.12f * fs), 0.0f);
        vt_test::add_kick_burst(kick, 0, fs, 0.70f);
        for (float s : kick) {
            (void)eng.process_sample(s);
        }
        for (size_t i = 0; i < static_cast<size_t>(gap_ms * 0.001f * fs); ++i) {
            (void)eng.process_sample(0.0f);
        }

        vt_test::VocalFormantGenerator gen;
        gen.configure_vowel(520.0f, 1450.0f, fs);
        int perc_cnt = 0;
        int lock_i = -1;
        const size_t dur = static_cast<size_t>(0.20f * fs);
        for (size_t i = 0; i < dur; ++i) {
            const float env = 0.35f * std::min(1.0f, static_cast<float>(i) / (0.010f * fs));
            (void)eng.process_sample(gen.step(85.0f, env, fs));
            if (eng.last_percussion().triggered) {
                ++perc_cnt;
            }
            const auto& tf = eng.last_tonal();
            if (lock_i < 0 && tf.voiced && std::abs(tf.f0_hz - 85.0f) / 85.0f < 0.03f) {
                lock_i = static_cast<int>(i);
            }
        }
        const float lock_ms = (lock_i >= 0) ? (1000.0f * static_cast<float>(lock_i) / fs) : 999.0f;
        VT_CHECK_MSG(perc_cnt == 0,
                     "Kick -> %.0f ms gap -> 85 Hz vowel triggered %d spurious perc hits", gap_ms, perc_cnt);
        VT_CHECK_MSG(lock_i >= 0 && lock_ms < 20.0f,
                     "Kick -> %.0f ms gap -> 85 Hz vowel lock latency %.2f ms >= 20 ms", gap_ms, lock_ms);
    }
}

}  // namespace

int main() {
    test_post_tonal_and_simultaneous_percussion_detection();
    test_44100hz_pitch_lock_latency();
    test_80hz_harmonic_vowel_steady_pitch_accuracy();
    test_post_kick_vowel_no_spurious_percussion();
    return vt_test::finish_tests("test_challenger_regressions");
}
