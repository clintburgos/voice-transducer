#include "test_common.hpp"
#include "dsp/transducer_engine.hpp"

#include <algorithm>
#include <cfenv>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>
#include <vector>
#if defined(__APPLE__)
#include <pthread.h>
#include <pthread/qos.h>
#endif

namespace {

inline double thread_cpu_ms_now() noexcept {
#if defined(_WIN32)
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
#else
    struct timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 +
           static_cast<double>(ts.tv_nsec) * 1e-6;
#endif
}

std::vector<float> run_engine_copy(const std::vector<float>& input, float fs, float dry_mix) {
    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, dry_mix});

    std::vector<float> out(input.size() * 2, 0.0f);
    constexpr size_t kBlock = 64;
    for (size_t pos = 0; pos < input.size(); pos += kBlock) {
        const size_t n = std::min(kBlock, input.size() - pos);
        engine.process_block(input.data() + pos, out.data() + pos * 2, n);
    }
    return out;
}

void verify_prefix_invariance(const char* label, const std::vector<float>& base_in, float fs, float dry_mix) {
    const std::vector<float> baseline = run_engine_copy(base_in, fs, dry_mix);
    const size_t N = base_in.size();
    const std::vector<size_t> cutoffs = {1, 17, 64, 193, 512, 1600, 2400};

    for (size_t k : cutoffs) {
        if (k >= N) {
            continue;
        }

        // Case A: zeroed future tail samples[k..N-1]
        std::vector<float> zero_tail = base_in;
        std::fill(zero_tail.begin() + static_cast<ptrdiff_t>(k), zero_tail.end(), 0.0f);
        const std::vector<float> out_zero = run_engine_copy(zero_tail, fs, dry_mix);

        // Case B: +/- 1.0f alternating impulses in future tail
        std::vector<float> impulse_tail = base_in;
        for (size_t i = k; i < N; ++i) {
            impulse_tail[i] = (i % 2 == 0) ? 1.0f : -1.0f;
        }
        const std::vector<float> out_imp = run_engine_copy(impulse_tail, fs, dry_mix);

        // Case C: NaN / +Inf / -Inf in future tail
        std::vector<float> extreme_tail = base_in;
        for (size_t i = k; i < N; ++i) {
            if (i % 3 == 0) {
                extreme_tail[i] = std::numeric_limits<float>::quiet_NaN();
            } else if (i % 3 == 1) {
                extreme_tail[i] = std::numeric_limits<float>::infinity();
            } else {
                extreme_tail[i] = -std::numeric_limits<float>::infinity();
            }
        }
        const std::vector<float> out_ext = run_engine_copy(extreme_tail, fs, dry_mix);

        const size_t prefix_bytes = k * 2 * sizeof(float);
        VT_CHECK_MSG(std::memcmp(baseline.data(), out_zero.data(), prefix_bytes) == 0,
                     "%s (dry=%.2f) prefix k=%zu altered by zeroed future", label, dry_mix, k);
        VT_CHECK_MSG(std::memcmp(baseline.data(), out_imp.data(), prefix_bytes) == 0,
                     "%s (dry=%.2f) prefix k=%zu altered by +/-1 impulses in future", label, dry_mix, k);
        VT_CHECK_MSG(std::memcmp(baseline.data(), out_ext.data(), prefix_bytes) == 0,
                     "%s (dry=%.2f) prefix k=%zu altered by NaN/Inf in future", label, dry_mix, k);
    }
}

void test_causal_prefix_invariance() {
    constexpr float fs = 48000.0f;
    constexpr size_t N = 4096;

    // 1. Silent input
    std::vector<float> silent(N, 0.0f);
    verify_prefix_invariance("silent", silent, fs, 0.0f);

    // 2. Percussive input (kick + snare + hihat)
    std::vector<float> perc(N, 0.0f);
    vt_test::add_kick_burst(perc, 100, fs, 0.7f);
    vt_test::add_snare_burst(perc, 1200, fs, 0.6f);
    vt_test::add_hihat_burst(perc, 2300, fs, 0.5f);
    verify_prefix_invariance("percussive", perc, fs, 0.0f);

    // 3. Tonal input (10 ms ramped vowel singing)
    std::vector<float> tonal(N, 0.0f);
    vt_test::VocalFormantGenerator gen;
    gen.configure_vowel(730.0f, 1090.0f, fs);
    for (size_t i = 0; i < N; ++i) {
        const float env = std::min(1.0f, static_cast<float>(i) / (0.010f * fs)) * 0.45f;
        tonal[i] = gen.step(140.0f, env, fs);
    }
    verify_prefix_invariance("tonal", tonal, fs, 0.0f);

    // 4. Simultaneous percussive + tonal input (with dry_mix = 0.0 and 0.25)
    std::vector<float> sim(N, 0.0f);
    for (size_t i = 0; i < N; ++i) {
        sim[i] = 0.6f * perc[i] + 0.6f * tonal[i];
    }
    verify_prefix_invariance("simultaneous", sim, fs, 0.0f);
    verify_prefix_invariance("simultaneous_dry", sim, fs, 0.25f);

    // 5. Block vs sample-by-sample bit-exact equivalence
    vt::TransducerEngine eng_sample;
    eng_sample.configure(vt::EngineConfig{fs, 0.15f});
    std::vector<float> out_sample(N * 2, 0.0f);
    for (size_t i = 0; i < N; ++i) {
        const vt::StereoSample s = eng_sample.process_sample(sim[i]);
        out_sample[2 * i] = s.l;
        out_sample[2 * i + 1] = s.r;
    }
    const std::vector<float> out_block = run_engine_copy(sim, fs, 0.15f);
    VT_CHECK_MSG(std::memcmp(out_sample.data(), out_block.data(), N * 2 * sizeof(float)) == 0,
                 "process_block(64) must be bit-exact with process_sample()");
}

void test_10s_live_rate_benchmark() {
    constexpr float fs = 48000.0f;
    constexpr size_t total_samples = 480000;  // 10.0 seconds @ 48 kHz
    constexpr size_t block_frames = 64;       // 1.333 ms hardware period
    constexpr size_t num_blocks = total_samples / block_frames;

    std::vector<float> input(total_samples, 0.0f);
    vt_test::VocalFormantGenerator gen;
    gen.configure_vowel(520.0f, 1450.0f, fs);
    for (size_t i = 0; i < total_samples; ++i) {
        const float t = static_cast<float>(i) / fs;
        const float f0 = 110.0f + 80.0f * std::sin(vt::kTwoPi * 0.4f * t);
        const float env = 0.35f * (0.6f + 0.4f * std::sin(vt::kTwoPi * 1.2f * t));
        input[i] = gen.step(f0, env, fs);
    }
    for (size_t b = 0; b < 20; ++b) {
        const size_t base = b * 24000;
        if (base + 18000 < total_samples) {
            vt_test::add_kick_burst(input, base + 1000, fs, 0.55f);
            vt_test::add_snare_burst(input, base + 9000, fs, 0.50f);
            vt_test::add_hihat_burst(input, base + 16000, fs, 0.45f);
        }
    }

    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    // Warm up caches for 16 blocks before timing.
    std::vector<float> block_out(block_frames * 2, 0.0f);
    for (size_t w = 0; w < 16; ++w) {
        engine.process_block(input.data() + w * block_frames, block_out.data(), block_frames);
    }
    engine.reset();

    std::vector<double> block_cpu_ms(num_blocks, 0.0);
    double sum_cpu_ms = 0.0;
    double max_cpu_ms = 0.0;
    double max_wall_ms = 0.0;
    for (size_t b = 0; b < num_blocks; ++b) {
        const float* in_ptr = input.data() + b * block_frames;
        const auto w0 = std::chrono::steady_clock::now();
        const double c0_ms = thread_cpu_ms_now();
        engine.process_block(in_ptr, block_out.data(), block_frames);
        const double c1_ms = thread_cpu_ms_now();
        const auto w1 = std::chrono::steady_clock::now();

        const double cpu_ms = c1_ms - c0_ms;
        const double wall_ms =
            std::chrono::duration<double, std::milli>(w1 - w0).count();

        block_cpu_ms[b] = cpu_ms;
        sum_cpu_ms += cpu_ms;
        max_cpu_ms = std::max(max_cpu_ms, cpu_ms);
        max_wall_ms = std::max(max_wall_ms, wall_ms);
    }

    std::sort(block_cpu_ms.begin(), block_cpu_ms.end());
    const double avg_cpu_ms = sum_cpu_ms / static_cast<double>(num_blocks);
    const double p50_cpu_ms = block_cpu_ms[num_blocks / 2];
    const double p99_cpu_ms = block_cpu_ms[static_cast<size_t>(0.99 * num_blocks)];
    const double p999_cpu_ms = block_cpu_ms[static_cast<size_t>(0.999 * num_blocks)];

#if defined(_WIN32)
    std::printf("  [Benchmark 10s @ 48kHz/64f WALL] avg=%.4f ms, p50=%.4f ms, p99=%.4f ms, p99.9=%.4f ms, max=%.4f ms (wall_max=%.4f ms)\n",
                avg_cpu_ms, p50_cpu_ms, p99_cpu_ms, p999_cpu_ms, max_cpu_ms, max_wall_ms);
#else
    std::printf("  [Benchmark 10s @ 48kHz/64f CPU] avg=%.4f ms, p50=%.4f ms, p99=%.4f ms, p99.9=%.4f ms, max=%.4f ms (wall_max=%.4f ms)\n",
                avg_cpu_ms, p50_cpu_ms, p99_cpu_ms, p999_cpu_ms, max_cpu_ms, max_wall_ms);
#endif

    const bool in_ci = (std::getenv("CI") != nullptr && std::getenv("CI")[0] != '\0');
    const double p999_limit_ms = in_ci ? 3.0 : 1.333;

    VT_CHECK_MSG(avg_cpu_ms < 0.50, "average block CPU time %.4f ms exceeds << 1.33 ms", avg_cpu_ms);
    VT_CHECK_MSG(p99_cpu_ms < 1.333, "p99 block CPU time %.4f ms exceeds 1.333 ms period", p99_cpu_ms);
    VT_CHECK_MSG(p999_cpu_ms < p999_limit_ms, "p99.9 block CPU time %.4f ms exceeds %.3f ms limit",
                 p999_cpu_ms, p999_limit_ms);
#if !defined(_WIN32)
    // Only assert single-block max when measuring thread CPU time; steady_clock wall time includes OS preemption spikes.
    VT_CHECK_MSG(max_cpu_ms < 15.0, "max block CPU time %.4f ms exceeds 15 ms ceiling", max_cpu_ms);
#endif
    VT_CHECK(engine.safety_metrics().non_finite_count == 0);
}

}  // namespace

int main() {
#if defined(FE_DFL_DISABLE_DENORMS_ENV)
    std::fesetenv(FE_DFL_DISABLE_DENORMS_ENV);
#endif
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    test_causal_prefix_invariance();
    test_10s_live_rate_benchmark();
    return vt_test::finish_tests("test_causality_and_latency");
}
