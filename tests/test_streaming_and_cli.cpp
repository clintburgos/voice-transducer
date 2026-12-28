#include "test_common.hpp"
#include "audio/auhal_engine.hpp"
#include "audio/device_registry.hpp"
#include "dsp/spsc_ring.hpp"

#include <sys/wait.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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
}

}  // namespace

int main() {
    run_dual_clock_resampler_case(+150.0);
    run_dual_clock_resampler_case(-150.0);
    test_device_registry_headless();
    test_cli_smoke();
    return vt_test::finish_tests("test_streaming_and_cli");
}
