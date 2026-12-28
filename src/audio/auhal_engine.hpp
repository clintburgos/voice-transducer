#pragma once
// Drives low-latency CoreAudio input and dual output AudioUnits over SPSC rings with filtered-PI drift resampling and xrun/callback timing telemetry.

#include "audio/device_registry.hpp"
#include "dsp/spsc_ring.hpp"
#include "dsp/transducer_engine.hpp"
#include "dsp/types.hpp"

#include <AudioUnit/AudioUnit.h>
#include <CoreAudio/CoreAudio.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vt {

class FilteredPiResampler {
public:
    static constexpr double kFilterTauSec = 0.350;
    static constexpr double kMaxPiCorr = 0.002;
    static constexpr size_t kStartupFadeFrames = 16;

    FilteredPiResampler() noexcept {
        configure(kDefaultSampleRate, kDefaultSampleRate, 128);
    }

    void configure(double engine_sr, double out_sr, size_t target_prefill_frames) noexcept {
        engine_sr_ = (std::isfinite(engine_sr) && engine_sr > 0.0) ? engine_sr : static_cast<double>(kDefaultSampleRate);
        out_sr_ = (std::isfinite(out_sr) && out_sr > 0.0) ? out_sr : static_cast<double>(kDefaultSampleRate);
        base_step_ = engine_sr_ / out_sr_;
        target_prefill_ = std::max<size_t>(target_prefill_frames, 4);
        kp_ = 1.0 / engine_sr_;
        ki_ = 0.3 / engine_sr_;
        reset();
    }

    void reset() noexcept {
        win_[0] = StereoSample{};
        win_[1] = StereoSample{};
        win_[2] = StereoSample{};
        win_[3] = StereoSample{};
        frac_ = 0.0;
        err_filt_ = 0.0;
        err_integral_ = 0.0;
        pi_corr_ = 0.0;
        started_ = false;
        fade_pos_ = 0;
    }

    double current_pi_correction() const noexcept {
        return pi_corr_;
    }

    double current_step() const noexcept {
        return base_step_ * (1.0 + pi_corr_);
    }

    bool is_started() const noexcept {
        return started_;
    }

    template <size_t Cap>
    size_t pull_stereo(SpscRing<StereoSample, Cap>& ring,
                       StereoSample* out_frames,
                       size_t count,
                       uint64_t& underrun_count) noexcept {
        if (out_frames == nullptr || count == 0) {
            return 0;
        }

        if (!started_) {
            if (ring.available_read() < target_prefill_) {
                std::fill_n(out_frames, count, StereoSample{});
                return count;
            }
            StereoSample s1{};
            StereoSample s2{};
            StereoSample s3{};
            if (!ring.pop(s1) || !ring.pop(s2) || !ring.pop(s3)) {
                std::fill_n(out_frames, count, StereoSample{});
                return count;
            }
            win_[0] = StereoSample{};
            win_[1] = s1;
            win_[2] = s2;
            win_[3] = s3;
            frac_ = 0.0;
            started_ = true;
            fade_pos_ = 0;
        }

        const double avail_before = static_cast<double>(ring.available_read()) + (2.0 - frac_);
        const double step = base_step_ * (1.0 + pi_corr_);
        bool block_underrun = false;

        for (size_t i = 0; i < count; ++i) {
            while (frac_ >= 1.0) {
                win_[0] = win_[1];
                win_[1] = win_[2];
                win_[2] = win_[3];
                StereoSample next{};
                if (ring.pop(next)) {
                    win_[3] = next;
                } else {
                    win_[3] = StereoSample{};
                    block_underrun = true;
                }
                frac_ -= 1.0;
            }

            const float t = static_cast<float>(frac_);
            StereoSample y{
                hermite4(win_[0].l, win_[1].l, win_[2].l, win_[3].l, t),
                hermite4(win_[0].r, win_[1].r, win_[2].r, win_[3].r, t)};

            if (fade_pos_ < kStartupFadeFrames) {
                const float g = static_cast<float>(fade_pos_ + 1) / static_cast<float>(kStartupFadeFrames);
                y.l *= g;
                y.r *= g;
                ++fade_pos_;
            }

            y.l = std::clamp(std::isfinite(y.l) ? y.l : 0.0f, -1.0f, 1.0f);
            y.r = std::clamp(std::isfinite(y.r) ? y.r : 0.0f, -1.0f, 1.0f);
            out_frames[i] = y;
            frac_ += step;
        }

        if (block_underrun) {
            ++underrun_count;
        }

        const double avail_after = static_cast<double>(ring.available_read()) + (2.0 - frac_);
        const double avail_mid = 0.5 * (avail_before + avail_after);
        const double err = avail_mid - static_cast<double>(target_prefill_);
        const double dt = static_cast<double>(count) / out_sr_;
        const double alpha = 1.0 - std::exp(-dt / kFilterTauSec);
        err_filt_ += alpha * (err - err_filt_);

        const double raw_pi = kp_ * err_filt_ + ki_ * err_integral_;
        const bool sat_hi = (raw_pi >= kMaxPiCorr) && (err_filt_ > 0.0);
        const bool sat_lo = (raw_pi <= -kMaxPiCorr) && (err_filt_ < 0.0);
        if (!sat_hi && !sat_lo) {
            err_integral_ += err_filt_ * dt;
            const double max_int = (ki_ > 0.0) ? (kMaxPiCorr / ki_) : 0.0;
            err_integral_ = std::clamp(err_integral_, -max_int, max_int);
        }
        pi_corr_ = std::clamp(kp_ * err_filt_ + ki_ * err_integral_, -kMaxPiCorr, kMaxPiCorr);

        return count;
    }

private:
    static float hermite4(float ym1, float y0, float y1, float y2, float t) noexcept {
        const float c0 = y0;
        const float c1 = 0.5f * (y1 - ym1);
        const float c2 = ym1 - 2.5f * y0 + 2.0f * y1 - 0.5f * y2;
        const float c3 = 0.5f * (y2 - ym1) + 1.5f * (y0 - y1);
        return ((c3 * t + c2) * t + c1) * t + c0;
    }

    double engine_sr_ = 48000.0;
    double out_sr_ = 48000.0;
    double base_step_ = 1.0;
    size_t target_prefill_ = 128;
    double kp_ = 1.0 / 48000.0;
    double ki_ = 0.3 / 48000.0;

    StereoSample win_[4]{};
    double frac_ = 0.0;
    double err_filt_ = 0.0;
    double err_integral_ = 0.0;
    double pi_corr_ = 0.0;
    bool started_ = false;
    size_t fade_pos_ = 0;
};

struct AuhalConfig {
    AudioDeviceInfo input_device;
    AudioDeviceInfo output_device;
    std::optional<AudioDeviceInfo> aux_output_device;
    uint32_t buffer_frames = 64;
    double sample_rate = 48000.0;
    float dry_mix = 0.0f;
};

struct AuhalStats {
    double engine_sr = 48000.0;
    double actual_in_sr = 48000.0;
    double actual_out_sr = 48000.0;
    double actual_aux_sr = 0.0;
    uint32_t actual_in_frames = 64;
    uint32_t actual_out_frames = 64;
    uint32_t actual_aux_frames = 0;
    size_t target_prefill_primary = 128;
    size_t target_prefill_aux = 0;
    uint64_t input_callbacks = 0;
    uint64_t output_callbacks = 0;
    uint64_t aux_callbacks = 0;
    uint64_t primary_underruns = 0;
    uint64_t primary_overruns = 0;
    uint64_t aux_underruns = 0;
    uint64_t aux_overruns = 0;
    double max_callback_ms = 0.0;
    double avg_callback_ms = 0.0;
    float peak_abs = 0.0f;
    uint64_t non_finite_count = 0;
};

class AuhalEngine {
public:
    static constexpr size_t kRingCapacity = 16384;

    AuhalEngine() noexcept = default;
    ~AuhalEngine();

    AuhalEngine(const AuhalEngine&) = delete;
    AuhalEngine& operator=(const AuhalEngine&) = delete;

    bool start(const AuhalConfig& cfg, std::string& err_msg);
    void stop();

    bool is_running() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    AuhalStats snapshot_stats() const noexcept;

private:
    struct OutputStream {
        AudioUnit unit = nullptr;
        uint32_t channels = 0;
        double actual_sr = 0.0;
        uint32_t actual_frames = 0;
        size_t target_prefill = 0;
        FilteredPiResampler resampler;
        SpscRing<StereoSample, kRingCapacity> ring;
        std::vector<StereoSample> scratch;
        std::atomic<uint64_t> callbacks{0};
        uint64_t rt_underruns = 0;
        std::atomic<uint64_t> underruns{0};
        std::atomic<uint64_t> overruns{0};
    };

    static OSStatus input_callback(void* in_ref_con,
                                   AudioUnitRenderActionFlags* io_action_flags,
                                   const AudioTimeStamp* in_time_stamp,
                                   UInt32 in_bus_number,
                                   UInt32 in_number_frames,
                                   AudioBufferList* io_data);

    static OSStatus primary_render_callback(void* in_ref_con,
                                            AudioUnitRenderActionFlags* io_action_flags,
                                            const AudioTimeStamp* in_time_stamp,
                                            UInt32 in_bus_number,
                                            UInt32 in_number_frames,
                                            AudioBufferList* io_data);

    static OSStatus aux_render_callback(void* in_ref_con,
                                        AudioUnitRenderActionFlags* io_action_flags,
                                        const AudioTimeStamp* in_time_stamp,
                                        UInt32 in_bus_number,
                                        UInt32 in_number_frames,
                                        AudioBufferList* io_data);

    OSStatus handle_input(AudioUnitRenderActionFlags* io_action_flags,
                          const AudioTimeStamp* in_time_stamp,
                          UInt32 in_bus_number,
                          UInt32 in_number_frames) noexcept;

    static OSStatus handle_output(OutputStream& stream,
                                  AudioUnitRenderActionFlags* io_action_flags,
                                  UInt32 in_number_frames,
                                  AudioBufferList* io_data) noexcept;

    void cleanup_units();

    AuhalConfig cfg_{};
    std::atomic<bool> running_{false};

    AudioUnit in_unit_ = nullptr;
    uint32_t in_channels_ = 0;
    double engine_sr_ = 48000.0;
    double actual_in_sr_ = 48000.0;
    uint32_t actual_in_frames_ = 64;

    TransducerEngine dsp_engine_{};
    std::vector<float> mono_scratch_;
    std::vector<float> stereo_float_scratch_;
    std::vector<StereoSample> stereo_sample_scratch_;
    std::vector<float> auhal_in_storage_;
    std::vector<uint8_t> auhal_in_abl_bytes_;

    OutputStream primary_;
    OutputStream aux_;
    bool has_aux_ = false;

    double mach_ns_per_tick_ = 1.0;
    std::atomic<uint64_t> input_callbacks_{0};
    std::atomic<uint64_t> max_callback_ns_{0};
    std::atomic<uint64_t> total_callback_ns_{0};
    std::atomic<float> peak_abs_{0.0f};
    uint64_t rt_output_non_finite_{0};
    std::atomic<uint64_t> non_finite_count_{0};
};

}  // namespace vt
