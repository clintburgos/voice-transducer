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
    VT_CHECK(std::string(vt_version()) == "1.1.0");
    VT_CHECK(vt_preset_count() >= 15);
    VT_CHECK(vt_preset_name(0) != nullptr && vt_preset_description(0) != nullptr);

    vt_config_t ccfg{};
    vt_default_config(&ccfg);
    VT_CHECK(ccfg.struct_size == sizeof(vt_config_t));
    VT_CHECK(ccfg.sample_rate == 48000.0f);
    VT_CHECK(std::abs(ccfg.drone_ratio - 1.5f) < 1e-5f);
    VT_CHECK(vt_apply_preset("bass-sub", &ccfg) == 1);
    VT_CHECK(ccfg.min_f0_hz == 35.0f);
    VT_CHECK_MSG(std::abs(ccfg.perc_cooldown_ms - 28.0f) < 1e-4f,
                 "bass-sub perc_cooldown_ms expected 28.0, got %.2f", ccfg.perc_cooldown_ms);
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
    // Verify vt_process_block_stems parity against vt_process_sample_stems.
    {
        vt_engine_t* e1 = vt_create(&ccfg);
        vt_engine_t* e2 = vt_create(&ccfg);
        vt_set_drone_ratio(e1, 4.0f / 3.0f);
        vt_set_drone_ratio(e2, 4.0f / 3.0f);
        std::vector<vt_stems_t> blk(64), seq(64);
        vt_process_block_stems(e1, in.data(), blk.data(), 64);
        for (size_t i = 0; i < 64; ++i) vt_process_sample_stems(e2, in[i], &seq[i]);
        for (size_t i = 0; i < 64; ++i) {
            VT_CHECK(std::abs(blk[i].mix_l - seq[i].mix_l) < 1e-6f);
            VT_CHECK(std::abs(blk[i].tonal_r - seq[i].tonal_r) < 1e-6f);
            VT_CHECK(std::abs(blk[i].kick_l - seq[i].kick_l) < 1e-6f);
        }
        // Verify drone stays active independently of Mute T.
        vt_set_drone(e1, 220.0f, 0.5f);
        vt_set_tonal_mute(e1, 1);
        float drone_pk = 0.0f;
        for (int i = 0; i < 512; ++i) {
            vt_stems_t ds{};
            vt_process_sample_stems(e1, 0.0f, &ds);
            drone_pk = std::max(drone_pk, std::abs(ds.tonal_l));
        }
        VT_CHECK_MSG(drone_pk > 0.05f, "Drone bus was muted by tonal_mute (pk=%.5f)", drone_pk);
        vt_destroy(e1);
        vt_destroy(e2);
    }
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

void test_v040_dsp_regressions() {
    constexpr float fs = 48000.0f;

    // 1. scat & whisper-tonal presets enable breath_bypass by default; whisper-tonal is tonal-only.
    {
        vt::EngineConfig cfg{};
        VT_CHECK(vt::apply_preset("scat", cfg));
        VT_CHECK_MSG(cfg.breath_bypass, "Expected scat preset to enable breath_bypass by default");
        VT_CHECK(vt::apply_preset("whisper-tonal", cfg));
        VT_CHECK_MSG(cfg.tonal_only && cfg.breath_bypass && cfg.sub_level == 0.0f,
                     "Expected whisper-tonal preset to be tonal-only with breath_bypass and sub=0");
    }

    // 1b. Sub-70 Hz fast lock (55 Hz bass locks well before 35 ms full 32 Hz buffer fill)
    // and rough voicing_d_prime_exit scaling for cold-start vocal fry.
    {
        vt::EngineConfig cfg{};
        cfg.sample_rate = fs;
        cfg.min_f0_hz = 32.0f;
        cfg.tonal_only = true;
        cfg.voicing_d_prime_exit = 0.45f;
        vt::TransducerEngine eng;
        eng.configure(cfg);
        int first_voiced = -1;
        for (size_t i = 0; i < static_cast<size_t>(0.08f * fs); ++i) {
            const float env = 0.45f * std::min(1.0f, static_cast<float>(i) / 240.0f);
            (void)eng.process_sample(env * std::sin(vt::kTwoPi * 55.0f * static_cast<float>(i) / fs));
            if (first_voiced < 0 && eng.last_tonal().voiced) {
                first_voiced = static_cast<int>(i);
            }
        }
        const float lock_ms = (first_voiced >= 0) ? (1000.0f * static_cast<float>(first_voiced) / fs) : 999.0f;
        std::printf("  [FastLock 55Hz] locked at %.2f ms (f0=%.2f Hz)\n", lock_ms, eng.last_tonal().f0_hz);
        VT_CHECK_MSG(first_voiced >= 0 && lock_ms < 32.0f,
                     "Sub-70 Hz fast lock too slow (first_voiced=%d, %.2f ms)", first_voiced, lock_ms);
    }

    // 2. Sub-octave (-1 oct) fade below ~28 Hz: 35 Hz lip roll (sub = 17.5 Hz) must not dump sub-audible rumble.
    {
        vt::TonalSynth synth;
        synth.configure(fs, vt::SynthVoice::SubBass, 1.0f, 1.0f, 0.0f, false, 1.5f, 0.0f, 0.0f);
        vt::TonalFeatures feat{};
        feat.voiced = true;
        feat.f0_hz = 35.0f;
        feat.env = 0.6f;
        feat.f1_hz = 500.0f;
        feat.f2_hz = 1500.0f;

        auto goertzel = [&](const std::vector<float>& x, float hz) -> float {
            const float w = vt::kTwoPi * hz / fs;
            const float c = 2.0f * std::cos(w);
            double s1 = 0.0, s2 = 0.0;
            for (float v : x) {
                const double s0 = v + c * s1 - s2;
                s2 = s1; s1 = s0;
            }
            const double re = s1 - s2 * std::cos(w);
            const double im = s2 * std::sin(w);
            return static_cast<float>(std::sqrt(re * re + im * im) / static_cast<double>(x.size()));
        };

        std::vector<float> buf_sub_on, buf_sub_off;
        for (size_t i = 0; i < 16000; ++i) {
            const auto s = synth.process_sample(feat);
            if (i >= 4000) buf_sub_on.push_back(s.l);
        }
        synth.configure(fs, vt::SynthVoice::SubBass, 1.0f, 1.0f, 0.0f, false, 0.0f, 0.0f, 0.0f);
        for (size_t i = 0; i < 16000; ++i) {
            const auto s = synth.process_sample(feat);
            if (i >= 4000) buf_sub_off.push_back(s.l);
        }
        const float mag_on = goertzel(buf_sub_on, 17.5f);
        const float mag_off = goertzel(buf_sub_off, 17.5f);
        std::printf("  [SubFloor 35Hz] 17.5Hz mag sub=1.5:%.6f sub=0.0:%.6f\n", mag_on, mag_off);
        VT_CHECK_MSG(std::abs(mag_on - mag_off) < 1e-4f,
                     "35 Hz lip roll leaked 17.5 Hz sub-octave energy (on=%.6f off=%.6f)", mag_on, mag_off);
    }

    // 3. Harmonic voice at 55 Hz must excite F1 (260-850 Hz) and F2 (650-3000 Hz) vowel resonators.
    {
        auto measure_f2_diff = [&](float f2_hz) -> float {
            vt::TonalSynth synth;
            synth.configure(fs, vt::SynthVoice::Harmonic, 1.0f, 1.6f, 0.0f, false, 0.0f, 0.0f, 0.0f);
            vt::TonalFeatures feat{};
            feat.voiced = true;
            feat.f0_hz = 55.0f;
            feat.env = 0.5f;
            feat.f1_hz = 500.0f;
            feat.f2_hz = f2_hz;
            double e = 0.0, de = 0.0;
            float prev = 0.0f;
            for (size_t i = 0; i < 12000; ++i) {
                const auto s = synth.process_sample(feat);
                if (i >= 4000) {
                    e += static_cast<double>(s.l) * s.l;
                    const float d = s.l - prev;
                    de += static_cast<double>(d) * d;
                }
                prev = s.l;
            }
            return (e > 1e-9) ? static_cast<float>(de / e) : 0.0f;
        };
        const float b_low = measure_f2_diff(820.0f);
        const float b_high = measure_f2_diff(2290.0f);
        std::printf("  [Harmonic 55Hz] F2 brightness oo=%.4f ee=%.4f\n", b_low, b_high);
        VT_CHECK_MSG(b_high > b_low * 1.50f,
                     "Harmonic voice at 55 Hz failed to excite F2 resonators (oo=%.4f ee=%.4f)", b_low, b_high);
    }

    // 4. Sa/Pa (1.5) vs Sa/Ma (4/3) drone ratio produces distinct spectra.
    {
        auto run_drone = [&](float ratio) -> float {
            vt::TonalSynth synth;
            synth.configure(fs, vt::SynthVoice::DroneOnly, 1.0f, 1.0f, 0.0f, false, 0.0f, 150.0f, 0.5f, ratio);
            vt::TonalFeatures feat{};
            const float target_hz = 200.0f;  // Exact 4/3 * 150 Hz = Ma
            const float w = vt::kTwoPi * target_hz / fs;
            const float c = 2.0f * std::cos(w);
            double s1 = 0.0, s2 = 0.0;
            for (size_t i = 0; i < 4800; ++i) {
                const float v = synth.process_sample(feat).l;
                const double s0 = v + c * s1 - s2;
                s2 = s1; s1 = s0;
            }
            const double re = s1 - s2 * std::cos(w);
            const double im = s2 * std::sin(w);
            return static_cast<float>(std::sqrt(re * re + im * im) / 4800.0);
        };
        const float pa_at_ma = run_drone(1.5f);
        const float ma_at_ma = run_drone(4.0f / 3.0f);
        VT_CHECK_MSG(ma_at_ma > pa_at_ma * 5.0f,
                     "Sa/Ma drone did not produce expected fourth partial (pa=%.5f ma=%.5f)", pa_at_ma, ma_at_ma);
    }
}

}  // namespace

int main() {
    test_presets_and_range_extensions();
    test_modes_and_stems();
    test_wav_io_and_c_api();
    test_v040_dsp_regressions();
    return vt_test::finish_tests("test_features_and_c_api");
}
