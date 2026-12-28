#pragma once
// Drives low-latency CoreAudio input and dual output AudioUnits over SPSC rings with drift resampling, stem routing, hot-plug listeners, and lock-free telemetry/MIDI/recording queues.

#include "audio/device_registry.hpp"
#include "audio/midi_io.hpp"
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
        for (size_t i = 0; i < 4; ++i) {
            win_[i] = StereoSample{};
            stem_win_[i] = StemOutputs{};
        }
        frac_ = 0.0;
        err_filt_ = 0.0;
        err_integral_ = 0.0;
        pi_corr_ = 0.0;
        started_ = false;
        fade_pos_ = 0;
    }

    double current_pi_correction() const noexcept { return pi_corr_; }
    double current_step() const noexcept { return base_step_ * (1.0 + pi_corr_); }
    bool is_started() const noexcept { return started_; }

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
            StereoSample s1{}, s2{}, s3{};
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
        update_loop(avail_before, static_cast<double>(ring.available_read()) + (2.0 - frac_), count);
        return count;
    }

    template <size_t Cap>
    size_t pull_stems(SpscRing<StemOutputs, Cap>& ring,
                      StemOutputs* out_frames,
                      size_t count,
                      uint64_t& underrun_count) noexcept {
        if (out_frames == nullptr || count == 0) {
            return 0;
        }

        if (!started_) {
            if (ring.available_read() < target_prefill_) {
                std::fill_n(out_frames, count, StemOutputs{});
                return count;
            }
            StemOutputs s1{}, s2{}, s3{};
            if (!ring.pop(s1) || !ring.pop(s2) || !ring.pop(s3)) {
                std::fill_n(out_frames, count, StemOutputs{});
                return count;
            }
            stem_win_[0] = StemOutputs{};
            stem_win_[1] = s1;
            stem_win_[2] = s2;
            stem_win_[3] = s3;
            frac_ = 0.0;
            started_ = true;
            fade_pos_ = 0;
        }

        const double avail_before = static_cast<double>(ring.available_read()) + (2.0 - frac_);
        const double step = base_step_ * (1.0 + pi_corr_);
        bool block_underrun = false;

        for (size_t i = 0; i < count; ++i) {
            while (frac_ >= 1.0) {
                stem_win_[0] = stem_win_[1];
                stem_win_[1] = stem_win_[2];
                stem_win_[2] = stem_win_[3];
                StemOutputs next{};
                if (ring.pop(next)) {
                    stem_win_[3] = next;
                } else {
                    stem_win_[3] = StemOutputs{};
                    block_underrun = true;
                }
                frac_ -= 1.0;
            }

            const float t = static_cast<float>(frac_);
            const float g = (fade_pos_ < kStartupFadeFrames)
                                ? (static_cast<float>(fade_pos_ + 1) / static_cast<float>(kStartupFadeFrames))
                                : 1.0f;
            if (fade_pos_ < kStartupFadeFrames) {
                ++fade_pos_;
            }

            auto interp_pair = [&](auto member) noexcept -> StereoSample {
                float l = hermite4((stem_win_[0].*member).l, (stem_win_[1].*member).l,
                                   (stem_win_[2].*member).l, (stem_win_[3].*member).l, t) * g;
                float r = hermite4((stem_win_[0].*member).r, (stem_win_[1].*member).r,
                                   (stem_win_[2].*member).r, (stem_win_[3].*member).r, t) * g;
                l = std::clamp(std::isfinite(l) ? l : 0.0f, -1.0f, 1.0f);
                r = std::clamp(std::isfinite(r) ? r : 0.0f, -1.0f, 1.0f);
                return StereoSample{l, r};
            };

            out_frames[i].mix = interp_pair(&StemOutputs::mix);
            out_frames[i].kick = interp_pair(&StemOutputs::kick);
            out_frames[i].snare = interp_pair(&StemOutputs::snare);
            out_frames[i].hat = interp_pair(&StemOutputs::hat);
            out_frames[i].tonal = interp_pair(&StemOutputs::tonal);
            out_frames[i].dry = interp_pair(&StemOutputs::dry);
            frac_ += step;
        }

        if (block_underrun) {
            ++underrun_count;
        }
        update_loop(avail_before, static_cast<double>(ring.available_read()) + (2.0 - frac_), count);
        return count;
    }

private:
    void update_loop(double avail_before, double avail_after, size_t count) noexcept {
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
    }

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
    StemOutputs stem_win_[4]{};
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
    bool follow_clock = false;
    uint32_t in_channel_1based = 0;  // 0 = average all channels, 1..N = single channel
    bool stems_mode = false;         // Route mix/kick/snare/hat/tonal/dry to aux ch 1..12
    bool enable_midi_events = false;
    MidiOutConfig midi_out{};
    bool enable_record_ring = false;
    bool ready_chime = false;
    float dry_mix = 0.0f;
    EngineConfig dsp_config{};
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
    float in_rms = 0.0f;
    float out_rms = 0.0f;
    uint64_t non_finite_count = 0;
    uint64_t clipped_count = 0;
    uint64_t kick_count = 0;
    uint64_t snare_count = 0;
    uint64_t hat_count = 0;
    float last_f0_hz = 0.0f;
    float last_f1_hz = 0.0f;
    float last_f2_hz = 0.0f;
    bool last_voiced = false;
    bool device_lost = false;
    bool sample_rate_changed = false;
};

class AuhalEngine {
public:
    static constexpr size_t kRingCapacity = 16384;
    static constexpr size_t kMidiRingCapacity = 1024;
    static constexpr size_t kRecordRingCapacity = 65536;

    AuhalEngine() noexcept = default;
    ~AuhalEngine();

    AuhalEngine(const AuhalEngine&) = delete;
    AuhalEngine& operator=(const AuhalEngine&) = delete;

    bool start(const AuhalConfig& cfg, std::string& err_msg);
    void stop();

    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    bool device_lost() const noexcept { return device_lost_.load(std::memory_order_acquire); }
    bool sample_rate_changed() const noexcept { return sr_changed_.load(std::memory_order_acquire); }

    // Lock-free runtime parameter setters (safe from main/MIDI thread).
    void set_bypass(bool bypass) noexcept { rt_bypass_.store(bypass, std::memory_order_relaxed); }
    void set_perc_mute(bool mute) noexcept { rt_perc_mute_.store(mute, std::memory_order_relaxed); }
    void set_tonal_mute(bool mute) noexcept { rt_tonal_mute_.store(mute, std::memory_order_relaxed); }
    void set_dry_mix(float mix) noexcept { rt_dry_mix_.store(std::clamp(mix, 0.0f, 1.0f), std::memory_order_relaxed); }
    void set_input_gain(float lin) noexcept { rt_input_gain_.store(std::clamp(lin, 0.01f, 64.0f), std::memory_order_relaxed); }
    void set_perc_level(float lvl) noexcept { rt_perc_level_.store(std::clamp(lvl, 0.0f, 2.0f), std::memory_order_relaxed); }
    void set_tonal_level(float lvl) noexcept { rt_tonal_level_.store(std::clamp(lvl, 0.0f, 2.0f), std::memory_order_relaxed); }
    void set_sub_level(float lvl) noexcept { rt_sub_level_.store(std::clamp(lvl, 0.0f, 2.0f), std::memory_order_relaxed); }

    size_t drain_midi_events(MidiEvent* out, size_t max_count) noexcept {
        return midi_ring_.pop_batch(out, max_count);
    }

    size_t drain_record_samples(StereoSample* out, size_t max_count) noexcept {
        return record_ring_.pop_batch(out, max_count);
    }

    // Returns NoteOff events for any currently latched tonal or drum MIDI notes (call after stop()).
    std::vector<MidiEvent> active_note_offs() const;

    AuhalStats snapshot_stats() const noexcept;

private:
    struct OutputStream {
        AudioUnit unit = nullptr;
        AudioDeviceID device_id = 0;
        uint32_t channels = 0;
        double actual_sr = 0.0;
        uint32_t actual_frames = 0;
        size_t target_prefill = 0;
        bool stems_mode = false;
        size_t chime_pos = 0;
        size_t chime_len = 0;
        FilteredPiResampler resampler;
        SpscRing<StereoSample, kRingCapacity> ring;
        SpscRing<StemOutputs, kRingCapacity> stem_ring;
        std::vector<StereoSample> scratch;
        std::vector<StemOutputs> stem_scratch;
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

    static OSStatus device_listener_proc(AudioObjectID object_id,
                                         UInt32 num_addresses,
                                         const AudioObjectPropertyAddress* addresses,
                                         void* client_data);

    OSStatus handle_input(AudioUnitRenderActionFlags* io_action_flags,
                          const AudioTimeStamp* in_time_stamp,
                          UInt32 in_bus_number,
                          UInt32 in_number_frames) noexcept;

    static OSStatus handle_output(OutputStream& stream,
                                  AudioUnitRenderActionFlags* io_action_flags,
                                  UInt32 in_number_frames,
                                  AudioBufferList* io_data) noexcept;

    void install_listeners();
    void remove_listeners();
    void cleanup_units();

    AuhalConfig cfg_{};
    std::atomic<bool> running_{false};
    std::atomic<bool> device_lost_{false};
    std::atomic<bool> sr_changed_{false};
    struct ListenedDevice {
        AudioDeviceID id = 0;
        double expected_sr = 0.0;
    };
    std::vector<ListenedDevice> listened_devices_;

    AudioUnit in_unit_ = nullptr;
    uint32_t in_channels_ = 0;
    uint32_t selected_in_ch_ = 0;  // 0 = average all, 1..N = single channel
    double engine_sr_ = 48000.0;
    double actual_in_sr_ = 48000.0;
    uint32_t actual_in_frames_ = 64;

    TransducerEngine dsp_engine_{};
    std::vector<float> mono_scratch_;
    std::vector<StereoSample> stereo_sample_scratch_;
    std::vector<StemOutputs> stem_sample_scratch_;
    std::vector<float> auhal_in_storage_;
    std::vector<uint8_t> auhal_in_abl_bytes_;

    OutputStream primary_;
    OutputStream aux_;
    bool has_aux_ = false;
    bool aux_stems_ = false;
    bool enable_midi_events_ = false;
    bool enable_record_ring_ = false;

    // Lock-free runtime parameter atomics.
    std::atomic<bool> rt_bypass_{false};
    std::atomic<bool> rt_perc_mute_{false};
    std::atomic<bool> rt_tonal_mute_{false};
    std::atomic<float> rt_dry_mix_{0.0f};
    std::atomic<float> rt_input_gain_{1.0f};
    std::atomic<float> rt_perc_level_{1.0f};
    std::atomic<float> rt_tonal_level_{1.0f};
    std::atomic<float> rt_sub_level_{0.25f};

    // MIDI emission state (RT-only except ring pop).
    SpscRing<MidiEvent, kMidiRingCapacity> midi_ring_;
    bool midi_tonal_active_ = false;
    uint8_t midi_tonal_note_ = 0;
    int kick_note_off_rem_ = 0;
    int snare_note_off_rem_ = 0;
    int hat_note_off_rem_ = 0;
    int midi_cc_decim_ = 0;

    // Optional lock-free recording buffer.
    SpscRing<StereoSample, kRecordRingCapacity> record_ring_;

    double mach_ns_per_tick_ = 1.0;
    std::atomic<uint64_t> input_callbacks_{0};
    std::atomic<uint64_t> max_callback_ns_{0};
    std::atomic<uint64_t> total_callback_ns_{0};
    std::atomic<float> peak_abs_{0.0f};
    std::atomic<float> in_rms_{0.0f};
    std::atomic<float> out_rms_{0.0f};
    uint64_t rt_output_non_finite_{0};
    std::atomic<uint64_t> non_finite_count_{0};
    std::atomic<uint64_t> clipped_count_{0};
    std::atomic<uint64_t> kick_count_{0};
    std::atomic<uint64_t> snare_count_{0};
    std::atomic<uint64_t> hat_count_{0};
    std::atomic<float> last_f0_hz_{0.0f};
    std::atomic<float> last_f1_hz_{0.0f};
    std::atomic<float> last_f2_hz_{0.0f};
    std::atomic<bool> last_voiced_{false};
};

}  // namespace vt
