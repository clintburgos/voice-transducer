#include "test_common.hpp"
#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"
#include "dsp/vt_c_api.h"
#include "dsp/wav_io.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <vector>

namespace {

void test_presets_and_range_extensions() {
    constexpr float fs = 48000.0f;

    // 1. Every listed preset must resolve cleanly.
    for (const char* name : vt::list_preset_names()) {
        vt::EngineConfig cfg{};
        VT_CHECK_MSG(vt::apply_preset(name, cfg), "Preset '%s' failed to apply", name);
    }
    vt::EngineConfig dummy{};
    VT_CHECK(!vt::apply_preset("nonexistent-preset", dummy));

    // Switching from whisper or vocal-coach back to default must not leak overrides.
    vt::EngineConfig sw{};
    VT_CHECK(vt::apply_preset("whisper", sw));
    VT_CHECK(sw.tonal_enter_db == -62.0f && sw.perc_thresh_scale == 0.65f);
    VT_CHECK(vt::apply_preset("vocal-coach", sw));
    VT_CHECK(sw.dry_mix == 0.5f && sw.voice == vt::SynthVoice::SawFormant);
    VT_CHECK(vt::apply_preset("default", sw));
    VT_CHECK_MSG(sw.dry_mix == 0.0f && sw.tonal_enter_db == -50.0f && sw.tonal_exit_db == -54.0f && sw.perc_thresh_scale == 1.0f,
                 "Preset switch leaked overrides (dry=%.2f enter=%.1f exit=%.1f perc=%.2f)",
                 sw.dry_mix, sw.tonal_enter_db, sw.tonal_exit_db, sw.perc_thresh_scale);

    // Live set_f0_range() switch (75 -> 35 Hz) must track 45 Hz without reconfiguring/resetting.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.tonal_only = true;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        eng.set_f0_range(35.0f, 800.0f);
        const size_t n = static_cast<size_t>(0.35f * fs);
        bool locked = false;
        float last_f0 = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / 480.0f);
            (void)eng.process_sample(env * std::sin(vt::kTwoPi * 45.0f * static_cast<float>(i) / fs));
            if (i > n / 2 && eng.last_tonal().voiced) {
                locked = true;
                last_f0 = eng.last_tonal().f0_hz;
            }
        }
        VT_CHECK_MSG(locked && std::abs(last_f0 - 45.0f) < 3.0f,
                     "Live set_f0_range(35,800) failed to track 45 Hz (voiced=%d, f0=%.2f)",
                     locked ? 1 : 0, last_f0);
    }

    // Verify perc_level scales stereo MIX output and bypass tracks non-finite inputs.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.perc_level = 0.0f;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        std::vector<float> kick_buf(static_cast<size_t>(0.25f * fs), 0.0f);
        vt_test::add_kick_burst(kick_buf, 480, fs, 0.75f);
        float max_mix = 0.0f;
        for (float x : kick_buf) {
            const auto s = eng.process_sample(x);
            max_mix = std::max(max_mix, std::max(std::abs(s.l), std::abs(s.r)));
        }
        VT_CHECK_MSG(max_mix < 1e-4f, "perc_level=0 leaked kick into stereo mix: %.5f", max_mix);

        cfg.bypass = true;
        eng.configure(cfg);
        (void)eng.process_sample(std::numeric_limits<float>::quiet_NaN());
        VT_CHECK_MSG(eng.safety_metrics().non_finite_count >= 1,
                     "non_finite_count did not increment on NaN while fully bypassed");
    }

    // 2. Low-register bass tracking (45 Hz throat bass / basso profundo with min_f0_hz = 35 Hz).
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.min_f0_hz = 35.0f;
        cfg.tonal_only = true;
        vt::TransducerEngine eng;
        eng.configure(cfg);

        const size_t n = static_cast<size_t>(0.35f * fs);
        bool locked = false;
        float last_f0 = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / 480.0f);
            const float x = env * std::sin(vt::kTwoPi * 45.0f * static_cast<float>(i) / fs);
            (void)eng.process_sample(x);
            if (i > n / 2 && eng.last_tonal().voiced) {
                locked = true;
                last_f0 = eng.last_tonal().f0_hz;
            }
        }
        std::printf("  [Bass 45Hz] voiced=%d, tracked=%.2f Hz\n", locked ? 1 : 0, last_f0);
        VT_CHECK_MSG(locked && std::abs(last_f0 - 45.0f) < 3.0f,
                     "45 Hz bass tracking failed (voiced=%d, f0=%.2f)", locked ? 1 : 0, last_f0);
    }

    // 3. High-register falsetto/soprano tracking (920 Hz with max_f0_hz = 1200 Hz).
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.max_f0_hz = 1200.0f;
        cfg.tonal_only = true;
        vt::TransducerEngine eng;
        eng.configure(cfg);

        const size_t n = static_cast<size_t>(0.25f * fs);
        bool locked = false;
        float last_f0 = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / 480.0f);
            const float x = env * std::sin(vt::kTwoPi * 920.0f * static_cast<float>(i) / fs);
            (void)eng.process_sample(x);
            if (i > n / 2 && eng.last_tonal().voiced) {
                locked = true;
                last_f0 = eng.last_tonal().f0_hz;
            }
        }
        std::printf("  [Soprano 920Hz] voiced=%d, tracked=%.2f Hz\n", locked ? 1 : 0, last_f0);
        VT_CHECK_MSG(locked && std::abs(last_f0 - 920.0f) < 25.0f,
                     "920 Hz soprano tracking failed (voiced=%d, f0=%.2f)", locked ? 1 : 0, last_f0);
    }
}

void test_modes_and_stems() {
    constexpr float fs = 48000.0f;
    std::vector<float> kick_buf(static_cast<size_t>(0.25f * fs), 0.0f);
    vt_test::add_kick_burst(kick_buf, 480, fs, 0.75f);

    // 1. tonal_only must produce zero percussion triggers on sharp kick burst.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.tonal_only = true;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        int trigs = 0;
        for (float x : kick_buf) {
            (void)eng.process_sample(x);
            if (eng.last_percussion().triggered) ++trigs;
        }
        VT_CHECK_MSG(trigs == 0, "tonal_only triggered %d drum hits", trigs);
    }

    // 2. perc_only must silence tonal synth on a steady 220 Hz tone.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.perc_only = true;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        float max_out = 0.0f;
        for (size_t i = 0; i < static_cast<size_t>(0.20f * fs); ++i) {
            const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / 480.0f);
            const auto s = eng.process_sample(env * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / fs));
            max_out = std::max(max_out, std::max(std::abs(s.l), std::abs(s.r)));
        }
        VT_CHECK_MSG(max_out < 1e-4f, "perc_only leaked tonal output %.5f", max_out);
    }

    // 3. Stems output isolates kick stem energy away from snare/hat/tonal.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        float kick_peak = 0.0f, snare_peak = 0.0f, hat_peak = 0.0f;
        for (float x : kick_buf) {
            vt::StemOutputs st{};
            (void)eng.process_sample_stems(x, st);
            kick_peak = std::max(kick_peak, std::abs(st.kick.l));
            snare_peak = std::max(snare_peak, std::abs(st.snare.l));
            hat_peak = std::max(hat_peak, std::abs(st.hat.l));
        }
        VT_CHECK_MSG(kick_peak > 0.1f && snare_peak < 1e-4f && hat_peak < 1e-4f,
                     "Stem isolation failed: kick=%.3f snare=%.3f hat=%.3f",
                     kick_peak, snare_peak, hat_peak);
    }

    // 4. allow_overlap keeps sustained tone voiced during a kick trigger (vs ducking when false).
    {
        const size_t total = static_cast<size_t>(0.35f * fs);
        std::vector<float> buf(total, 0.0f);
        for (size_t i = 0; i < total; ++i) {
            const float env = 0.14f * std::min(1.0f, static_cast<float>(i) / 480.0f);
            buf[i] = env * std::sin(vt::kTwoPi * 110.0f * static_cast<float>(i) / fs);
        }
        vt_test::add_kick_burst(buf, static_cast<size_t>(0.18f * fs), fs, 0.90f);

        auto run_case = [&](bool allow_overlap, int& kicks, bool& voiced_at_trig, int& voiced_during_50ms) {
            vt::EngineConfig cfg{};
            cfg.sample_rate = fs;
            cfg.allow_overlap = allow_overlap;
            cfg.min_f0_hz = 40.0f;
            vt::TransducerEngine eng;
            eng.configure(cfg);
            kicks = 0;
            voiced_at_trig = false;
            voiced_during_50ms = 0;
            int trig_sample = -1;
            for (size_t i = 0; i < total; ++i) {
                (void)eng.process_sample(buf[i]);
                if (eng.last_percussion().triggered && eng.last_percussion().drum == vt::DrumClass::Kick) {
                    ++kicks;
                    trig_sample = static_cast<int>(i);
                    if (eng.last_tonal().voiced) {
                        voiced_at_trig = true;
                    }
                }
                if (trig_sample >= 0 && static_cast<int>(i) < trig_sample + 2400 && eng.last_tonal().voiced) {
                    ++voiced_during_50ms;
                }
            }
        };

        int k_duck = 0, k_overlap = 0, vd_duck = 0, vd_overlap = 0;
        bool v_duck = false, v_overlap = false;
        run_case(false, k_duck, v_duck, vd_duck);
        run_case(true, k_overlap, v_overlap, vd_overlap);
        std::printf("  [Overlap] duck(k=%d,v=%d,50ms=%d) overlap(k=%d,v=%d,50ms=%d)\n",
                    k_duck, v_duck ? 1 : 0, vd_duck, k_overlap, v_overlap ? 1 : 0, vd_overlap);
        VT_CHECK_MSG(k_duck >= 1 && vd_duck == 0, "Expected full ducking when allow_overlap=false (k=%d, 50ms=%d)", k_duck, vd_duck);
        VT_CHECK_MSG(k_overlap >= 1 && vd_overlap > 1000, "Expected voiced overlap when allow_overlap=true (k=%d, 50ms=%d)", k_overlap, vd_overlap);
    }

    // 5. breath_bypass produces audible formant-shaped whisper (oo dark vs ee bright).
    {
        auto measure_whisper_brightness = [&](float f1, float f2) -> float {
            vt::TonalSynth synth;
            synth.configure(fs, vt::SynthVoice::SawFormant, 1.0f, 1.0f, 1.5f, true, 0.25f, 0.0f, 0.0f);
            vt::TonalFeatures feat{};
            feat.voiced = false;
            feat.env = 0.4f;
            feat.f1_hz = f1;
            feat.f2_hz = f2;
            float e = 0.0f, de = 0.0f, prev = 0.0f;
            for (size_t i = 0; i < 6000; ++i) {
                const auto s = synth.process_sample(feat);
                if (i >= 1500) {
                    e += s.l * s.l;
                    const float d = s.l - prev;
                    de += d * d;
                }
                prev = s.l;
            }
            VT_CHECK_MSG(e > 0.05f, "breath_bypass whisper output energy too low: %.5f", e);
            return de / e;
        };
        const float b_oo = measure_whisper_brightness(320.0f, 950.0f);
        const float b_ee = measure_whisper_brightness(320.0f, 2150.0f);
        std::printf("  [Whisper] brightness oo=%.4f ee=%.4f\n", b_oo, b_ee);
        VT_CHECK_MSG(b_ee > b_oo * 1.4f,
                     "breath_bypass failed to morph F1/F2 vowel formants (oo=%.4f ee=%.4f)", b_oo, b_ee);
    }

    // 6. Noise gate blocks quiet floor while passing loud signal.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.noise_gate_db = -30.0f;
        cfg.tonal_only = true;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        float max_quiet = 0.0f;
        for (size_t i = 0; i < 4096; ++i) {
            const float x = 0.01f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / fs);  // -40 dBFS
            const auto s = eng.process_sample(x);
            max_quiet = std::max(max_quiet, std::abs(s.l));
        }
        VT_CHECK_MSG(max_quiet < 1e-3f, "Noise gate failed to suppress -40 dBFS signal (peak=%.5f)", max_quiet);
    }
}

void test_wav_io_and_c_api() {
    // 1. Float32 stereo WAV write/read round-trip.
    const std::filesystem::path tmp_dir = std::filesystem::temp_directory_path();
    const std::string wav_path = (tmp_dir / "vt_test_roundtrip.wav").string();
    std::vector<vt::StereoSample> frames(1024);
    for (size_t i = 0; i < frames.size(); ++i) {
        const float v = 0.5f * std::sin(vt::kTwoPi * 440.0f * static_cast<float>(i) / 48000.0f);
        frames[i] = vt::StereoSample{v, v};
    }
    std::string err;
    VT_CHECK_MSG(vt::write_wav_stereo_f32(wav_path, 48000, frames.data(), frames.size(), err),
                 "write_wav_stereo_f32 failed: %s", err.c_str());

    vt::WavData loaded;
    VT_CHECK_MSG(vt::read_wav_mono(wav_path, loaded, err),
                 "read_wav_mono failed: %s", err.c_str());
    VT_CHECK(loaded.sample_rate == 48000);
    VT_CHECK(loaded.mono_samples.size() == frames.size());
    float max_diff = 0.0f;
    for (size_t i = 0; i < frames.size(); ++i) {
        max_diff = std::max(max_diff, std::abs(loaded.mono_samples[i] - frames[i].l));
    }
    VT_CHECK_MSG(max_diff < 1e-5f, "WAV round-trip error %.6f", max_diff);
    std::remove(wav_path.c_str());

    // 1b. Corrupt WAV claiming 1.5 GB data chunk on a 44-byte file must not OOM/crash.
    {
        const std::string bad_wav = (tmp_dir / "vt_test_corrupt.wav").string();
        {
            std::ofstream f(bad_wav, std::ios::binary);
            VT_CHECK(f.is_open());
            const uint8_t hdr[44] = {
                'R','I','F','F', 0xFF,0xFF,0xFF,0x7F, 'W','A','V','E',
                'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x80,0xBB,0,0, 0,0x77,1,0, 2,0, 16,0,
                'd','a','t','a', 0x00,0x00,0x00,0x60
            };
            f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
        }
        vt::WavData bad_loaded;
        std::string bad_err;
        const bool ok = vt::read_wav_mono(bad_wav, bad_loaded, bad_err);
        std::remove(bad_wav.c_str());
        VT_CHECK_MSG(!ok || bad_loaded.mono_samples.empty(),
                     "Corrupt 1.5 GB WAV header unexpectedly yielded %zu samples",
                     bad_loaded.mono_samples.size());
    }

    // 2. extern "C" ABI v2 full lifecycle, runtime setters, stems & preset metadata.
    VT_CHECK(vt_api_version() == VT_API_VERSION);
    VT_CHECK(vt_version() != nullptr);
    VT_CHECK(vt_preset_count() >= 14);
    VT_CHECK(vt_preset_name(0) != nullptr && vt_preset_description(0) != nullptr);

    vt_config_t ccfg{};
    vt_default_config(&ccfg);
    VT_CHECK(ccfg.struct_size == sizeof(vt_config_t));
    VT_CHECK(ccfg.sample_rate == 48000.0f);
    VT_CHECK(vt_apply_preset("bass-sub", &ccfg) == 1);
    VT_CHECK(ccfg.min_f0_hz == 35.0f);
    VT_CHECK(vt_apply_preset("drone-only", &ccfg) == 1);
    VT_CHECK(ccfg.voice_id == static_cast<int>(vt::SynthVoice::DroneOnly));
    VT_CHECK(vt_apply_preset("vocal-coach", &ccfg) == 1);
    VT_CHECK(ccfg.voice_id == static_cast<int>(vt::SynthVoice::SawFormant));
    VT_CHECK(vt_apply_preset("no-such-preset", &ccfg) == 0);

    vt_engine_t* eng = vt_create(&ccfg);
    VT_CHECK(eng != nullptr);
    std::vector<float> in(256, 0.0f);
    std::vector<float> out(512, 0.0f);
    for (size_t i = 0; i < in.size(); ++i) {
        in[i] = 0.4f * std::sin(vt::kTwoPi * 110.0f * static_cast<float>(i) / 48000.0f);
    }
    vt_process_block(eng, in.data(), out.data(), in.size());
    vt_stems_t st{};
    vt_process_sample_stems(eng, 0.1f, &st);
    vt_set_bypass_mode(eng, 1);
    vt_set_bypass(eng, 1);
    // Run 8192 samples (170 ms) so both the 4 ms crossfade and SafetyMixer DC blocker tail settle.
    for (int i = 0; i < 8192; ++i) {
        float l = 0.0f, r = 0.0f;
        vt_process_sample(eng, 0.5f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / 48000.0f), &l, &r);
        if (i == 8191) {
            VT_CHECK_MSG(std::abs(l) < 1e-3f && std::abs(r) < 1e-3f,
                         "MuteWet bypass did not silence output: l=%.5f r=%.5f", l, r);
        }
    }
    vt_set_bypass_mode(eng, 0);
    vt_set_input_gain(eng, 2.0f);
    for (int i = 0; i < 512; ++i) {
        float l = 0.0f, r = 0.0f;
        vt_process_sample(eng, 0.2f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / 48000.0f), &l, &r);
        (void)l; (void)r;
    }
    // With Dry bypass and input_gain=2.0, verify sine passes gained (x_clean = 0.4):
    float peak_dry_gained = 0.0f;
    for (int i = 0; i < 512; ++i) {
        float l = 0.0f, r = 0.0f;
        vt_process_sample(eng, 0.2f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / 48000.0f), &l, &r);
        peak_dry_gained = std::max(peak_dry_gained, std::abs(l));
    }
    VT_CHECK_MSG(peak_dry_gained > 0.30f,
                 "Dry bypass did not pass post-gain x_clean signal (peak=%.4f)", peak_dry_gained);

    vt_features_t feat{};
    vt_safety_metrics_t safety{};
    vt_get_last_features(eng, &feat);
    vt_get_safety_metrics(eng, &safety);
    VT_CHECK(safety.non_finite_count == 0);
    VT_CHECK(safety.peak_abs <= 1.0f);
    vt_destroy(eng);
}

}  // namespace

int main() {
    test_presets_and_range_extensions();
    test_modes_and_stems();
    test_wav_io_and_c_api();
    return vt_test::finish_tests("test_features_and_c_api");
}
