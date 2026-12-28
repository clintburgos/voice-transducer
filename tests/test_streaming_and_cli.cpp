#include "test_common.hpp"
#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"
#include "dsp/spsc_ring.hpp"
#include "dsp/wav_io.hpp"

#include <sys/wait.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int run_cli_capture(const std::string& args, std::string& output) {
    output.clear();
    const std::string cmd = "./voice-transducer " + args + " 2>&1";
    FILE* pipe = popen(cmd.c_str(), "r");
    if (pipe == nullptr) {
        return -1;
    }
    char buf[512];
    while (std::fgets(buf, sizeof(buf), pipe) != nullptr) {
        output += buf;
    }
    const int status = pclose(pipe);
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    return -1;
}

void run_dual_clock_resampler_case(double skew_ppm) {
    constexpr double kEngineSr = 48000.0;
    constexpr double kOutSrNominal = 44100.0;
    const double kOutSrActual = kOutSrNominal * (1.0 + skew_ppm * 1e-6);
    constexpr double kDurationSec = 4.0;
    constexpr size_t kTotalProdFrames = static_cast<size_t>(kDurationSec * kEngineSr);
    constexpr size_t kTargetPrefill = 192;
    constexpr float kSineFreq = 220.0f;

    vt::SpscRing<vt::StereoSample, 16384> ring;
    vt::FilteredPiResampler resampler;
    resampler.configure(kEngineSr, kOutSrNominal, kTargetPrefill);

    uint32_t rng = (skew_ppm >= 0.0) ? 0x12345678u : 0x87654321u;
    size_t prod_frames_done = 0;
    double prod_time_sec = 0.0;
    double cons_time_sec = 0.0;
    double phase = 0.0;
    const double phase_inc = static_cast<double>(kSineFreq) / kEngineSr;

    uint64_t underruns = 0;
    uint64_t overruns = 0;
    std::vector<vt::StereoSample> out_all;
    out_all.reserve(static_cast<size_t>(kDurationSec * kOutSrActual) + 512);

    std::vector<vt::StereoSample> prod_block(128);
    std::vector<vt::StereoSample> cons_block(128);

    // Deterministic event-driven simulation of asynchronous producer & consumer clocks with wakeup jitter.
    while (prod_frames_done < kTotalProdFrames) {
        if (prod_time_sec <= cons_time_sec) {
            const size_t jitter = static_cast<size_t>(vt::xorshift32(rng) % 33u);  // 48..80 frames
            const size_t n = std::min(size_t{48} + jitter, kTotalProdFrames - prod_frames_done);
            for (size_t i = 0; i < n; ++i) {
                const float ang = vt::kTwoPi * static_cast<float>(phase);
                prod_block[i] = vt::StereoSample{0.5f * std::sin(ang), 0.5f * std::cos(ang)};
                phase += phase_inc;
                if (phase >= 1.0) {
                    phase -= 1.0;
                }
            }
            const size_t pushed = ring.push_batch(prod_block.data(), n);
            if (pushed < n) {
                ++overruns;
            }
            prod_frames_done += n;
            prod_time_sec += static_cast<double>(n) / kEngineSr;
        } else {
            const size_t jitter = static_cast<size_t>(vt::xorshift32(rng) % 37u);  // 40..76 frames
            const size_t n = size_t{40} + jitter;
            resampler.pull_stereo(ring, cons_block.data(), n, underruns);
            out_all.insert(out_all.end(), cons_block.begin(), cons_block.begin() + static_cast<ptrdiff_t>(n));
            cons_time_sec += static_cast<double>(n) / kOutSrActual;
        }
    }

    // Drain remaining consumer time up to kDurationSec - 5 ms so prefill stays buffered.
    while (cons_time_sec + 0.005 < kDurationSec) {
        const size_t n = 58;
        resampler.pull_stereo(ring, cons_block.data(), n, underruns);
        out_all.insert(out_all.end(), cons_block.begin(), cons_block.begin() + static_cast<ptrdiff_t>(n));
        cons_time_sec += static_cast<double>(n) / kOutSrActual;
    }

    VT_CHECK(resampler.is_started());
    VT_CHECK_MSG(underruns == 0, "Skew %.0f ppm had %llu underruns", skew_ppm,
                 static_cast<unsigned long long>(underruns));
    VT_CHECK_MSG(overruns == 0, "Skew %.0f ppm had %llu overruns", skew_ppm,
                 static_cast<unsigned long long>(overruns));
    VT_CHECK(out_all.size() > static_cast<size_t>(3.5 * kOutSrActual));

    // Skip startup silence + 16-frame fade-in (first 100 ms), then verify clean continuous 220 Hz sine.
    const size_t start_idx = static_cast<size_t>(0.10 * kOutSrNominal);
    std::vector<float> left_chan;
    left_chan.reserve(out_all.size() - start_idx);
    float max_step_diff = 0.0f;
    for (size_t i = 0; i < out_all.size(); ++i) {
        VT_CHECK(std::isfinite(out_all[i].l) && std::isfinite(out_all[i].r));
        VT_CHECK(out_all[i].l >= -1.0f && out_all[i].l <= 1.0f);
        VT_CHECK(out_all[i].r >= -1.0f && out_all[i].r <= 1.0f);
        if (i >= start_idx) {
            left_chan.push_back(out_all[i].l);
            if (i > start_idx) {
                max_step_diff = std::max(max_step_diff, std::abs(out_all[i].l - out_all[i - 1].l));
            }
        }
    }

    // Ideal step diff for 0.5 * sin(2*pi*220/44100 * n) is ~0.01567. Discontinuity/glitch would jump >> 0.05.
    const float rms = vt_test::compute_rms(left_chan.data(), left_chan.size());
    const float est_f0 = vt_test::estimate_output_f0_hz(
        left_chan.data() + left_chan.size() / 2,
        static_cast<size_t>(0.10 * kOutSrNominal),
        static_cast<float>(kOutSrNominal),
        100.0f, 400.0f);

    std::printf("  [Resampler skew=%+.0f ppm] frames=%zu, xruns=(u=%llu, o=%llu), rms=%.4f, f0=%.2f Hz, max_step=%.5f\n",
                skew_ppm, out_all.size(),
                static_cast<unsigned long long>(underruns),
                static_cast<unsigned long long>(overruns),
                rms, est_f0, max_step_diff);

    VT_CHECK_MSG(std::abs(rms - 0.35355f) < 0.02f, "Unexpected sine RMS %.4f", rms);
    VT_CHECK_MSG(std::abs(est_f0 - kSineFreq) / kSineFreq < 0.005f,
                 "Output frequency %.2f Hz drifted from %.1f Hz", est_f0, kSineFreq);
    VT_CHECK_MSG(max_step_diff < 0.030f, "Resampled sine had step discontinuity %.5f", max_step_diff);
}

void test_device_registry_headless() {
    const std::vector<vt::AudioDeviceInfo> devices = vt::enumerate_devices();
    VT_CHECK_MSG(!devices.empty(), "CoreAudio enumerate_devices() returned 0 devices");

    std::ostringstream oss;
    vt::print_device_list(devices, oss);
    const std::string list_str = oss.str();
    VT_CHECK(!list_str.empty());
    VT_CHECK(list_str.find("sr:") != std::string::npos);

    // Resolve default input & output without opening any audio stream.
    const auto def_in = vt::resolve_device(devices, "", true, false);
    const auto def_out = vt::resolve_device(devices, "", false, true);
    if (def_in.has_value()) {
        VT_CHECK(def_in->input_channels > 0);
        const auto by_id = vt::resolve_device(devices, std::to_string(def_in->id), true, false);
        VT_CHECK(by_id.has_value() && by_id->id == def_in->id);
        if (def_in->name.size() >= 4) {
            const auto by_sub = vt::resolve_device(devices, def_in->name.substr(0, 4), true, false);
            VT_CHECK(by_sub.has_value() && by_sub->input_channels > 0);
        }
    }
    if (def_out.has_value()) {
        VT_CHECK(def_out->output_channels > 0);
        const auto by_id = vt::resolve_device(devices, std::to_string(def_out->id), false, true);
        VT_CHECK(by_id.has_value() && by_id->id == def_out->id);
        if (def_out->name.size() >= 4) {
            const auto by_sub = vt::resolve_device(devices, def_out->name.substr(0, 4), false, true);
            VT_CHECK(by_sub.has_value() && by_sub->output_channels > 0);
        }
    }

    const auto invalid = vt::resolve_device(devices, "__nonexistent_device__", true, false);
    VT_CHECK(!invalid.has_value());
}

void test_cli_smoke() {
    std::string out;

    const int rc_help = run_cli_capture("--help", out);
    VT_CHECK_MSG(rc_help == 0, "--help exited with %d", rc_help);
    VT_CHECK(out.find("--list-devices") != std::string::npos);
    VT_CHECK(out.find("--buffer") != std::string::npos);
    VT_CHECK(out.find("--stem-layout") != std::string::npos);
    VT_CHECK(out.find("--midi-only") != std::string::npos);

    const int rc_ver = run_cli_capture("--version", out);
    VT_CHECK_MSG(rc_ver == 0 && out.find("1.1.0") != std::string::npos, "--version failed: %s", out.c_str());

    const int rc_s8 = run_cli_capture("--stem-layout stereo8 --lock-timbre --hop-ms 10 --bypass-note 60 --in-ch all --in __nonexistent_device__", out);
    VT_CHECK_MSG(rc_s8 != 0 && out.find("Unable to resolve input device") != std::string::npos,
                 "v1.1.0 flags (stereo8/lock-timbre/hop-ms/bypass-note/in-ch all) failed parsing: %s", out.c_str());

    const int rc_s6 = run_cli_capture("--stem-layout stereo6_3to8 --in __nonexistent_device__", out);
    VT_CHECK_MSG(rc_s6 != 0 && out.find("Unable to resolve input device") != std::string::npos,
                 "stereo6_3to8 failed parsing: %s", out.c_str());

    const int rc_save_only = run_cli_capture("--save-profile vt_test_save_only_tmp --save-only", out);
    VT_CHECK_MSG(rc_save_only == 0 && out.find("Saved profile") != std::string::npos,
                 "--save-profile --save-only failed: %s", out.c_str());
    const int rc_prof_defaults = run_cli_capture("--profile vt_test_save_only_tmp --wait-for-device --stem-layout stereo6_3to8 --save-profile vt_test_save_only_tmp2 --save-only", out);
    VT_CHECK_MSG(rc_prof_defaults == 0, "--profile + --wait-for-device + stereo6_3to8 failed: %s", out.c_str());
    if (const char* home = std::getenv("HOME")) {
        const std::string p1 = std::string(home) + "/.config/voice-transducer/vt_test_save_only_tmp.cfg";
        const std::string p2 = std::string(home) + "/.config/voice-transducer/vt_test_save_only_tmp2.cfg";
        std::ifstream ifs(p2);
        std::string cfg_txt((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        VT_CHECK_MSG(cfg_txt.find("watchdog_ms=2000") != std::string::npos,
                     "Default profile suppressed watchdog_ms=2000 under --wait-for-device:\n%s", cfg_txt.c_str());
        VT_CHECK_MSG(cfg_txt.find("stem_start_ch=3") != std::string::npos,
                     "Default profile suppressed stem_start_ch=3 under stereo6_3to8:\n%s", cfg_txt.c_str());
        std::remove(p1.c_str());
        std::remove(p2.c_str());
    }

    const int rc_midionly_err = run_cli_capture("--midi-only", out);
    VT_CHECK_MSG(rc_midionly_err != 0 && out.find("--midi-out") != std::string::npos,
                 "--midi-only without --midi-out should fail: %s", out.c_str());

    const int rc_bad_mich = run_cli_capture("--midi-in-ch 17", out);
    VT_CHECK_MSG(rc_bad_mich != 0, "--midi-in-ch 17 should fail");

    const int rc_bad_layout = run_cli_capture("--stem-layout bad", out);
    VT_CHECK_MSG(rc_bad_layout != 0, "--stem-layout bad should fail");

    const int rc_list = run_cli_capture("--list-devices", out);
    VT_CHECK_MSG(rc_list == 0, "--list-devices exited with %d", rc_list);
    VT_CHECK(out.find("sr:") != std::string::npos);

    const int rc_bad_buf = run_cli_capture("--buffer 10", out);
    VT_CHECK_MSG(rc_bad_buf != 0, "--buffer 10 unexpectedly succeeded");

    const int rc_bad_sr = run_cli_capture("--sr 12345", out);
    VT_CHECK_MSG(rc_bad_sr != 0, "--sr 12345 unexpectedly succeeded");

    const int rc_bad_mix = run_cli_capture("--dry-mix 2.5", out);
    VT_CHECK_MSG(rc_bad_mix != 0, "--dry-mix 2.5 unexpectedly succeeded");

    const int rc_bad_in = run_cli_capture("--in __nonexistent_device__", out);
    VT_CHECK_MSG(rc_bad_in != 0, "--in __nonexistent_device__ unexpectedly succeeded");

    const int rc_bad_flag = run_cli_capture("--not-a-real-flag", out);
    VT_CHECK_MSG(rc_bad_flag != 0, "--not-a-real-flag unexpectedly succeeded");
    // VoiceOver UX: parse errors must be single-line (no full --help dump).
    VT_CHECK_MSG(out.find("Usage:") == std::string::npos,
                 "Parse error unexpectedly dumped full usage text: %s", out.c_str());

    const int rc_presets = run_cli_capture("--list-presets", out);
    VT_CHECK_MSG(rc_presets == 0 && out.find("bass-sub") != std::string::npos,
                 "--list-presets failed (rc=%d)", rc_presets);

    const int rc_json = run_cli_capture("--list-devices --json", out);
    VT_CHECK_MSG(rc_json == 0 && out.find("\"available_sample_rates\"") != std::string::npos,
                 "--list-devices --json failed (rc=%d)", rc_json);
    VT_CHECK_MSG(out.find("1000000000") == std::string::npos,
                 "--list-devices --json leaked bogus continuous rate bound: %s", out.c_str());

    const int rc_conflict = run_cli_capture("--tonal-only --perc-only", out);
    VT_CHECK_MSG(rc_conflict != 0 && out.find("Conflicting flags") != std::string::npos,
                 "--tonal-only --perc-only should fail cleanly: %s", out.c_str());

    const int rc_bad_f0 = run_cli_capture("--min-f0 200 --max-f0 200", out);
    VT_CHECK_MSG(rc_bad_f0 != 0 && out.find("min-f0") != std::string::npos,
                 "--min-f0 200 --max-f0 200 should fail cleanly: %s", out.c_str());

    const int rc_bad_prof = run_cli_capture("--save-profile ../escape_test", out);
    VT_CHECK_MSG(rc_bad_prof != 0 && out.find("Invalid profile name") != std::string::npos,
                 "--save-profile path traversal was not rejected: %s", out.c_str());

    const int rc_dry_preset = run_cli_capture("--dry-mix 0.2 --preset vocal-coach --save-profile __vt_reg__ --offline-in __missing__.wav --offline-out /tmp/vt_no.wav", out);
    (void)rc_dry_preset;
    {
        const char* home = std::getenv("HOME");
        if (home != nullptr) {
            const std::string ppath = std::string(home) + "/.config/voice-transducer/__vt_reg__.cfg";
            FILE* pf = std::fopen(ppath.c_str(), "r");
            VT_CHECK_MSG(pf != nullptr, "Expected saved profile at %s", ppath.c_str());
            if (pf != nullptr) {
                char buf[4096]{};
                const size_t n = std::fread(buf, 1, sizeof(buf) - 1, pf);
                std::fclose(pf);
                const std::string body(buf, n);
                VT_CHECK_MSG(body.find("dry_mix=0.2\n") != std::string::npos,
                             "Explicit --dry-mix 0.2 was clobbered by --preset vocal-coach:\n%s", body.c_str());
                VT_CHECK_MSG(body.find("formant_shift=") != std::string::npos && body.find("midi_ch=") != std::string::npos &&
                             body.find("tonal_mute_cc=") != std::string::npos && body.find("kick_hz_cc=") != std::string::npos &&
                             body.find("voice_cc=") != std::string::npos,
                             "Saved profile missing extended fields:\n%s", body.c_str());
            }
            std::remove(ppath.c_str());
        }
    }

    const int rc_setup = run_cli_capture("--check-setup", out);
    VT_CHECK_MSG(rc_setup == 0 && out.find("setup check") != std::string::npos,
                 "--check-setup failed (rc=%d)", rc_setup);

    // Confirm --sr 96000 and --preset bass are accepted past flag parsing (fails only on nonexistent device).
    const int rc_96k = run_cli_capture("--sr 96000 --preset bass --in __nonexistent_device__", out);
    VT_CHECK_MSG(rc_96k != 0 && out.find("Unable to resolve input device") != std::string::npos,
                 "--sr 96000 --preset bass failed parsing: %s", out.c_str());

    // Confirm ambiguous substring matches fail loudly with candidate listing (if multiple Background devices exist).
    const auto all_devs = vt::enumerate_devices();
    int bg_out_count = 0;
    for (const auto& d : all_devs) {
        if (d.output_channels > 0 && d.name.find("Background") != std::string::npos) {
            ++bg_out_count;
        }
    }
    if (bg_out_count >= 2) {
        const auto amb = vt::resolve_device_checked(all_devs, "Background", false, true);
        VT_CHECK_MSG(!amb.device.has_value() && amb.ambiguous && amb.matches.size() >= 2,
                     "Ambiguous 'Background' should fail loudly");
        const int rc_amb = run_cli_capture("--aux-out Background", out);
        VT_CHECK_MSG(rc_amb != 0 && out.find("Ambiguous") != std::string::npos,
                     "--aux-out Background did not report ambiguity: %s", out.c_str());
    }

    // Offline WAV round-trip via CLI with feature CSV dump.
    const std::string in_wav = "/tmp/vt_cli_in.wav";
    const std::string out_wav = "/tmp/vt_cli_out.wav";
    const std::string out_csv = "/tmp/vt_cli_feat.csv";
    std::vector<vt::StereoSample> seed(1024);
    for (size_t i = 0; i < seed.size(); ++i) {
        const float v = 0.4f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / 48000.0f);
        seed[i] = vt::StereoSample{v, v};
    }
    std::string wav_err;
    VT_CHECK(vt::write_wav_stereo_f32(in_wav, 48000, seed.data(), seed.size(), wav_err));
    const int rc_off = run_cli_capture(
        "--offline-in " + in_wav + " --offline-out " + out_wav + " --dump-features " + out_csv + " --preset bass",
        out);
    VT_CHECK_MSG(rc_off == 0 && out.find("Offline complete") != std::string::npos,
                 "Offline CLI failed (rc=%d): %s", rc_off, out.c_str());
    std::remove(in_wav.c_str());
    std::remove(out_wav.c_str());
    std::remove(out_csv.c_str());

    // Portable vt-offline multichannel --in-ch, --offline-stems, and --dump-features verification.
    const std::string off_in = "/tmp/vt_off_2ch.wav";
    const std::string off_pfx = "/tmp/vt_off_stem";
    const std::string off_csv = "/tmp/vt_off_feat.csv";
    const std::string off_ch2 = "/tmp/vt_off_ch2.wav";
    std::vector<vt::StereoSample> two_ch(4096);
    for (size_t i = 0; i < two_ch.size(); ++i) {
        const float v = 0.45f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / 48000.0f);
        two_ch[i] = vt::StereoSample{v, 0.0f};  // ch1 = sine, ch2 = silence
    }
    VT_CHECK(vt::write_wav_stereo_f32(off_in, 48000, two_ch.data(), two_ch.size(), wav_err));

    auto run_off = [&](const std::string& args, std::string& o) -> int {
        o.clear();
        const std::string cmd = "./vt-offline " + args + " 2>&1";
        FILE* p = popen(cmd.c_str(), "r");
        if (!p) return -1;
        char b[512];
        while (std::fgets(b, sizeof(b), p)) o += b;
        int st = pclose(p);
        return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    };

    const int rc_vto1 = run_off("--offline-in " + off_in + " --in-ch 1 --offline-stems " + off_pfx +
                                " --dump-features " + off_csv + " --hop-ms 5 --preset bass-sub", out);
    VT_CHECK_MSG(rc_vto1 == 0 && out.find("Offline complete") != std::string::npos,
                 "vt-offline ch1 failed (rc=%d): %s", rc_vto1, out.c_str());
    for (const char* sfx : {"_mix.wav", "_kick.wav", "_snare.wav", "_hat.wav", "_tonal.wav", "_dry.wav"}) {
        const std::string p = off_pfx + sfx;
        FILE* sf = std::fopen(p.c_str(), "rb");
        VT_CHECK_MSG(sf != nullptr, "Missing vt-offline stem: %s", p.c_str());
        if (sf) std::fclose(sf);
        std::remove(p.c_str());
    }
    {
        FILE* cf = std::fopen(off_csv.c_str(), "r");
        VT_CHECK(cf != nullptr);
        if (cf) {
            char hdr[256]{};
            VT_CHECK(std::fgets(hdr, sizeof(hdr), cf) != nullptr);
            const std::string h(hdr);
            VT_CHECK_MSG(h.find("suppress_tonal") != std::string::npos &&
                         h.find("new_onset") != std::string::npos &&
                         h.find("accent") != std::string::npos &&
                         h.find("is_event") != std::string::npos &&
                         h.find("d_prime_min") != std::string::npos &&
                         h.find("gate_gain") != std::string::npos,
                         "vt-offline CSV missing required columns: %s", h.c_str());
            char line[512]{};
            int data_rows = 0;
            while (std::fgets(line, sizeof(line), cf) != nullptr) {
                const long smp = std::strtol(line, nullptr, 10);
                VT_CHECK_MSG(smp % 240 == 0, "Uniform-hop CSV leaked non-hop sample %ld", smp);
                VT_CHECK_MSG(std::string(line).find(",none,") != std::string::npos,
                             "CSV drum column did not use string label: %s", line);
                ++data_rows;
            }
            std::fclose(cf);
            VT_CHECK_MSG(data_rows == 18, "Expected 18 uniform-hop rows for 4096 frames / 240 hop, got %d", data_rows);
        }
    }
    const int rc_vto_ev = run_off("--offline-in " + off_in + " --in-ch 1 --dump-features " + off_csv +
                                  " --dump-events --hop-ms 5 --preset bass-sub", out);
    VT_CHECK_MSG(rc_vto_ev == 0, "vt-offline --dump-events failed: %s", out.c_str());
    {
        FILE* cf = std::fopen(off_csv.c_str(), "r");
        VT_CHECK(cf != nullptr);
        if (cf) {
            char line[512]{};
            (void)std::fgets(line, sizeof(line), cf);  // header
            int ev_rows = 0;
            while (std::fgets(line, sizeof(line), cf) != nullptr) ++ev_rows;
            std::fclose(cf);
            VT_CHECK_MSG(ev_rows >= 18, "Expected --dump-events rows >= 18, got %d", ev_rows);
        }
    }
    const int rc_vto_ver = run_off("--version", out);
    VT_CHECK_MSG(rc_vto_ver == 0 && out.find("1.1.0") != std::string::npos,
                 "vt-offline --version failed: %s", out.c_str());
    // Verify batch --offline-dir / --offline-out-dir / --json.
    const std::string batch_in = "/tmp/vt_batch_in_test";
    const std::string batch_out = "/tmp/vt_batch_out_test";
    (void)std::system(("rm -rf " + batch_in + " " + batch_out + " && mkdir -p " + batch_in).c_str());
    VT_CHECK(std::system(("cp " + off_in + " " + batch_in + "/take_a.wav").c_str()) == 0);
    const int rc_batch = run_off("--offline-dir " + batch_in + " --offline-out-dir " + batch_out + " --json --preset bass-sub", out);
    VT_CHECK_MSG(rc_batch == 0 && out.find("\"ok\": 1") != std::string::npos && out.find("\"count\": 1") != std::string::npos,
                 "vt-offline batch --json failed (rc=%d): %s", rc_batch, out.c_str());
    const int rc_batch_stems = run_off("--offline-dir " + batch_in + " --offline-out-dir " + batch_out + " --offline-stems /tmp/vt_bad", out);
    VT_CHECK_MSG(rc_batch_stems != 0, "vt-offline batch should reject --offline-stems instead of ignoring it");
    (void)std::system(("rm -rf " + batch_in + " " + batch_out).c_str());
    const int rc_vto2 = run_off("--offline-in " + off_in + " --in-ch 2 --offline-out " + off_ch2 + " --preset bass-sub", out);
    VT_CHECK_MSG(rc_vto2 == 0 && out.find("peak=0.0000") != std::string::npos,
                 "vt-offline ch2 (silent channel) was not silent: %s", out.c_str());
    const int rc_vto3 = run_off("--offline-in " + off_in + " --in-ch 3 --offline-out " + off_ch2, out);
    VT_CHECK_MSG(rc_vto3 != 0, "vt-offline --in-ch 3 should fail for 2ch WAV");

    std::remove(off_in.c_str());
    std::remove(off_csv.c_str());
    std::remove(off_ch2.c_str());
}

}  // namespace

int main() {
    run_dual_clock_resampler_case(+150.0);
    run_dual_clock_resampler_case(-150.0);
    test_device_registry_headless();
    test_cli_smoke();
    return vt_test::finish_tests("test_streaming_and_cli");
}
