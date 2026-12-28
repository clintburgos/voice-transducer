#include "test_common.hpp"
#include "dsp/transducer_engine.hpp"

#include <cmath>
#include <vector>

namespace {

struct PercObservation {
    int trigger_sample = -1;
    int output_sample = -1;
    vt::DrumClass drum = vt::DrumClass::None;
    int tonal_voiced_count = 0;
    int tonal_onset_count = 0;
    float peak_out = 0.0f;
};

PercObservation run_perc_burst(const std::vector<float>& input, size_t onset, float fs) {
    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    PercObservation obs{};
    for (size_t i = 0; i < input.size(); ++i) {
        const vt::StereoSample s = engine.process_sample(input[i]);
        const auto& pf = engine.last_percussion();
        const auto& tf = engine.last_tonal();

        if (i >= onset) {
            if (pf.triggered && obs.trigger_sample < 0) {
                obs.trigger_sample = static_cast<int>(i - onset);
                obs.drum = pf.drum;
            }
            const float mag = std::max(std::abs(s.l), std::abs(s.r));
            obs.peak_out = std::max(obs.peak_out, mag);
            if (obs.trigger_sample >= 0 && obs.output_sample < 0 && mag > 0.01f) {
                obs.output_sample = static_cast<int>(i - onset);
            }
        }
        if (tf.voiced) {
            ++obs.tonal_voiced_count;
        }
        if (tf.new_onset) {
            ++obs.tonal_onset_count;
        }
    }
    return obs;
}

void test_individual_percussion_classes() {
    constexpr float fs = 48000.0f;
    constexpr size_t total = static_cast<size_t>(0.50f * fs);
    constexpr size_t onset = static_cast<size_t>(0.05f * fs);
    constexpr float max_latency_ms = 15.0f;

    // 1. Kick plosive (90 Hz damped burst)
    {
        std::vector<float> buf(total, 0.0f);
        vt_test::add_kick_burst(buf, onset, fs, 0.70f);
        const PercObservation obs = run_perc_burst(buf, onset, fs);
        const float trig_ms = 1000.0f * static_cast<float>(obs.trigger_sample) / fs;
        const float out_ms = 1000.0f * static_cast<float>(obs.output_sample) / fs;
        std::printf("  [Kick] trig=%.2f ms, out=%.2f ms, class=%d, peak=%.3f, tonal_voiced=%d\n",
                    trig_ms, out_ms, static_cast<int>(obs.drum), obs.peak_out, obs.tonal_voiced_count);

        VT_CHECK_MSG(obs.trigger_sample >= 0, "Kick failed to trigger");
        VT_CHECK_MSG(trig_ms < max_latency_ms, "Kick trigger latency %.2f ms >= 15 ms", trig_ms);
        VT_CHECK_MSG(obs.output_sample >= 0 && out_ms < max_latency_ms,
                     "Kick measurable output latency %.2f ms >= 15 ms", out_ms);
        VT_CHECK_MSG(obs.drum == vt::DrumClass::Kick,
                     "Expected Kick class, got %d", static_cast<int>(obs.drum));
        VT_CHECK_MSG(obs.tonal_voiced_count == 0 && obs.tonal_onset_count == 0,
                     "Kick tail caused spurious tonal triggers (voiced=%d, onset=%d)",
                     obs.tonal_voiced_count, obs.tonal_onset_count);
        VT_CHECK(obs.peak_out > 0.05f);
    }

    // 2. Snare burst (body + broadband noise)
    {
        std::vector<float> buf(total, 0.0f);
        vt_test::add_snare_burst(buf, onset, fs, 0.65f);
        const PercObservation obs = run_perc_burst(buf, onset, fs);
        const float trig_ms = 1000.0f * static_cast<float>(obs.trigger_sample) / fs;
        const float out_ms = 1000.0f * static_cast<float>(obs.output_sample) / fs;
        std::printf("  [Snare] trig=%.2f ms, out=%.2f ms, class=%d, peak=%.3f, tonal_voiced=%d\n",
                    trig_ms, out_ms, static_cast<int>(obs.drum), obs.peak_out, obs.tonal_voiced_count);

        VT_CHECK_MSG(obs.trigger_sample >= 0, "Snare failed to trigger");
        VT_CHECK_MSG(trig_ms < max_latency_ms, "Snare trigger latency %.2f ms >= 15 ms", trig_ms);
        VT_CHECK_MSG(obs.output_sample >= 0 && out_ms < max_latency_ms,
                     "Snare measurable output latency %.2f ms >= 15 ms", out_ms);
        VT_CHECK_MSG(obs.drum == vt::DrumClass::Snare,
                     "Expected Snare class, got %d", static_cast<int>(obs.drum));
        VT_CHECK_MSG(obs.tonal_voiced_count == 0 && obs.tonal_onset_count == 0,
                     "Snare caused spurious tonal triggers (voiced=%d, onset=%d)",
                     obs.tonal_voiced_count, obs.tonal_onset_count);
        VT_CHECK(obs.peak_out > 0.05f);
    }

    // 3. Hi-hat fricative (7 kHz noise burst)
    {
        std::vector<float> buf(total, 0.0f);
        vt_test::add_hihat_burst(buf, onset, fs, 0.60f);
        const PercObservation obs = run_perc_burst(buf, onset, fs);
        const float trig_ms = 1000.0f * static_cast<float>(obs.trigger_sample) / fs;
        const float out_ms = 1000.0f * static_cast<float>(obs.output_sample) / fs;
        std::printf("  [HiHat] trig=%.2f ms, out=%.2f ms, class=%d, peak=%.3f, tonal_voiced=%d\n",
                    trig_ms, out_ms, static_cast<int>(obs.drum), obs.peak_out, obs.tonal_voiced_count);

        VT_CHECK_MSG(obs.trigger_sample >= 0, "HiHat failed to trigger");
        VT_CHECK_MSG(trig_ms < max_latency_ms, "HiHat trigger latency %.2f ms >= 15 ms", trig_ms);
        VT_CHECK_MSG(obs.output_sample >= 0 && out_ms < max_latency_ms,
                     "HiHat measurable output latency %.2f ms >= 15 ms", out_ms);
        VT_CHECK_MSG(obs.drum == vt::DrumClass::HiHat,
                     "Expected HiHat class, got %d", static_cast<int>(obs.drum));
        VT_CHECK_MSG(obs.tonal_voiced_count == 0 && obs.tonal_onset_count == 0,
                     "HiHat caused spurious tonal triggers (voiced=%d, onset=%d)",
                     obs.tonal_voiced_count, obs.tonal_onset_count);
        VT_CHECK(obs.peak_out > 0.05f);
    }
}

void test_beatbox_sequence() {
    constexpr float fs = 48000.0f;
    constexpr size_t total = static_cast<size_t>(1.20f * fs);
    std::vector<float> seq(total, 0.0f);

    const size_t t_kick = static_cast<size_t>(0.05f * fs);
    const size_t t_hat1 = static_cast<size_t>(0.30f * fs);
    const size_t t_snare = static_cast<size_t>(0.55f * fs);
    const size_t t_hat2 = static_cast<size_t>(0.80f * fs);

    vt_test::add_kick_burst(seq, t_kick, fs, 0.70f);
    vt_test::add_hihat_burst(seq, t_hat1, fs, 0.60f, 0x11112222u);
    vt_test::add_snare_burst(seq, t_snare, fs, 0.65f, 0x33334444u);
    vt_test::add_hihat_burst(seq, t_hat2, fs, 0.60f, 0x55556666u);

    vt::TransducerEngine engine;
    engine.configure(vt::EngineConfig{fs, 0.0f});

    std::vector<vt::DrumClass> classes;
    std::vector<size_t> times;
    int tonal_voiced = 0;

    for (size_t i = 0; i < total; ++i) {
        (void)engine.process_sample(seq[i]);
        const auto& pf = engine.last_percussion();
        const auto& tf = engine.last_tonal();
        if (pf.triggered) {
            classes.push_back(pf.drum);
            times.push_back(i);
        }
        if (tf.voiced) {
            ++tonal_voiced;
        }
    }

    VT_CHECK_MSG(classes.size() == 4, "Expected 4 triggers in beatbox sequence, got %zu", classes.size());
    if (classes.size() == 4) {
        VT_CHECK(classes[0] == vt::DrumClass::Kick);
        VT_CHECK(classes[1] == vt::DrumClass::HiHat);
        VT_CHECK(classes[2] == vt::DrumClass::Snare);
        VT_CHECK(classes[3] == vt::DrumClass::HiHat);

        VT_CHECK(times[0] >= t_kick && (times[0] - t_kick) < static_cast<size_t>(0.015f * fs));
        VT_CHECK(times[1] >= t_hat1 && (times[1] - t_hat1) < static_cast<size_t>(0.015f * fs));
        VT_CHECK(times[2] >= t_snare && (times[2] - t_snare) < static_cast<size_t>(0.015f * fs));
        VT_CHECK(times[3] >= t_hat2 && (times[3] - t_hat2) < static_cast<size_t>(0.015f * fs));
    }
    VT_CHECK_MSG(tonal_voiced == 0, "Beatbox sequence caused %d spurious voiced tonal frames", tonal_voiced);
}

}  // namespace

int main() {
    test_individual_percussion_classes();
    test_beatbox_sequence();
    return vt_test::finish_tests("test_percussion_path");
}
