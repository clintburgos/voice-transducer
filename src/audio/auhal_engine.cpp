// Drives low-latency CoreAudio input and dual output AudioUnits over SPSC rings with drift resampling, stem routing, hot-plug listeners, and lock-free telemetry/MIDI/recording queues.

#include "audio/auhal_engine.hpp"

#include <mach/mach_time.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fenv.h>
#include <thread>

namespace vt {
namespace {

inline void disable_denormals_rt() noexcept {
#if defined(FE_DFL_DISABLE_DENORMS_ENV)
    fesetenv(FE_DFL_DISABLE_DENORMS_ENV);
#elif defined(FE_DFL_DISABLE_SSE_DENORMS_ENV)
    fesetenv(FE_DFL_DISABLE_SSE_DENORMS_ENV);
#endif
}

bool supports_sample_rate(const AudioDeviceInfo& dev, double target_sr) {
    for (double r : dev.available_sample_rates) {
        if (std::abs(r - target_sr) < 0.5) {
            return true;
        }
    }
    return false;
}

void try_set_device_sample_rate(const AudioDeviceInfo& dev, double target_sr) {
    if (!supports_sample_rate(dev, target_sr)) {
        return;
    }

    Float64 current_sr = 0.0;
    UInt32 size = sizeof(current_sr);
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(dev.id, &addr, 0, nullptr, &size, &current_sr) == noErr &&
        std::abs(static_cast<double>(current_sr) - target_sr) < 0.5) {
        return;
    }

    Float64 requested = static_cast<Float64>(target_sr);
    if (AudioObjectSetPropertyData(dev.id, &addr, 0, nullptr, sizeof(requested), &requested) != noErr) {
        return;
    }

    for (int attempt = 0; attempt < 20; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        size = sizeof(current_sr);
        if (AudioObjectGetPropertyData(dev.id, &addr, 0, nullptr, &size, &current_sr) == noErr &&
            std::abs(static_cast<double>(current_sr) - target_sr) < 0.5) {
            break;
        }
    }
}

void try_set_device_buffer_frames(AudioDeviceID id, uint32_t frames) {
    UInt32 requested = frames;
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyBufferFrameSize,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    AudioObjectSetPropertyData(id, &addr, 0, nullptr, sizeof(requested), &requested);
}

uint32_t read_device_buffer_frames(AudioDeviceID id, uint32_t fallback) {
    UInt32 frames = fallback;
    UInt32 size = sizeof(frames);
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyBufferFrameSize,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, &frames) != noErr || frames == 0) {
        return fallback;
    }
    return frames;
}

double read_device_nominal_sr(AudioDeviceID id, double fallback) {
    Float64 sr = fallback;
    UInt32 size = sizeof(sr);
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, &sr) != noErr || sr <= 0.0) {
        return fallback;
    }
    return static_cast<double>(sr);
}

AudioStreamBasicDescription make_noninterleaved_f32_asbd(double sample_rate, uint32_t channels) {
    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = sample_rate;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
    asbd.mBytesPerPacket = sizeof(float);
    asbd.mFramesPerPacket = 1;
    asbd.mBytesPerFrame = sizeof(float);
    asbd.mChannelsPerFrame = channels;
    asbd.mBitsPerChannel = 32;
    return asbd;
}

AudioComponent find_auhal_component() {
    AudioComponentDescription desc{};
    desc.componentType = kAudioUnitType_Output;
    desc.componentSubType = kAudioUnitSubType_HALOutput;
    desc.componentManufacturer = kAudioUnitManufacturer_Apple;
    return AudioComponentFindNext(nullptr, &desc);
}

void update_atomic_max(std::atomic<uint64_t>& target, uint64_t val) noexcept {
    uint64_t cur = target.load(std::memory_order_relaxed);
    while (val > cur && !target.compare_exchange_weak(cur, val, std::memory_order_relaxed)) {
    }
}

void update_atomic_max(std::atomic<float>& target, float val) noexcept {
    float cur = target.load(std::memory_order_relaxed);
    while (val > cur && !target.compare_exchange_weak(cur, val, std::memory_order_relaxed)) {
    }
}

}  // namespace

AuhalEngine::~AuhalEngine() {
    stop();
}

OSStatus AuhalEngine::device_listener_proc(AudioObjectID object_id,
                                           UInt32 num_addresses,
                                           const AudioObjectPropertyAddress* addresses,
                                           void* client_data) {
    auto* self = static_cast<AuhalEngine*>(client_data);
    if (self == nullptr || addresses == nullptr || !self->running_.load(std::memory_order_acquire)) {
        return noErr;
    }
    for (UInt32 i = 0; i < num_addresses; ++i) {
        if (addresses[i].mSelector == kAudioDevicePropertyDeviceIsAlive) {
            UInt32 alive = 1;
            UInt32 size = sizeof(alive);
            const OSStatus err = AudioObjectGetPropertyData(object_id, &addresses[i], 0, nullptr, &size, &alive);
            if (err != noErr || alive == 0) {
                self->device_lost_.store(true, std::memory_order_release);
            }
        } else if (addresses[i].mSelector == kAudioDevicePropertyNominalSampleRate) {
            Float64 sr = 0.0;
            UInt32 size = sizeof(sr);
            if (AudioObjectGetPropertyData(object_id, &addresses[i], 0, nullptr, &size, &sr) == noErr && sr > 0.0) {
                for (const auto& ld : self->listened_devices_) {
                    if (ld.id == object_id && ld.expected_sr > 0.0 &&
                        std::abs(static_cast<double>(sr) - ld.expected_sr) > 0.5) {
                        self->sr_changed_.store(true, std::memory_order_release);
                        break;
                    }
                }
            }
        }
    }
    return noErr;
}

void AuhalEngine::install_listeners() {
    remove_listeners();
    auto add_for = [&](AudioDeviceID id, double expected_sr) {
        if (id == 0) {
            return;
        }
        for (const auto& existing : listened_devices_) {
            if (existing.id == id) {
                return;
            }
        }
        AudioObjectPropertyAddress alive_addr{
            kAudioDevicePropertyDeviceIsAlive,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain};
        AudioObjectPropertyAddress sr_addr{
            kAudioDevicePropertyNominalSampleRate,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain};
        AudioObjectAddPropertyListener(id, &alive_addr, &AuhalEngine::device_listener_proc, this);
        AudioObjectAddPropertyListener(id, &sr_addr, &AuhalEngine::device_listener_proc, this);
        listened_devices_.push_back(ListenedDevice{id, expected_sr});
    };
    add_for(cfg_.input_device.id, actual_in_sr_);
    if (has_primary_) {
        add_for(cfg_.output_device.id, primary_.actual_sr);
    }
    if (cfg_.aux_output_device.has_value()) {
        add_for(cfg_.aux_output_device->id, aux_.actual_sr);
    }
}

void AuhalEngine::remove_listeners() {
    AudioObjectPropertyAddress alive_addr{
        kAudioDevicePropertyDeviceIsAlive,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    AudioObjectPropertyAddress sr_addr{
        kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    for (const auto& ld : listened_devices_) {
        AudioObjectRemovePropertyListener(ld.id, &alive_addr, &AuhalEngine::device_listener_proc, this);
        AudioObjectRemovePropertyListener(ld.id, &sr_addr, &AuhalEngine::device_listener_proc, this);
    }
    listened_devices_.clear();
}

bool AuhalEngine::start(const AuhalConfig& cfg, std::string& err_msg) {
    stop();
    cfg_ = cfg;
    device_lost_.store(false, std::memory_order_release);
    sr_changed_.store(false, std::memory_order_release);

    if (cfg_.input_device.id == 0 || cfg_.input_device.input_channels == 0) {
        err_msg = "Invalid input device (no input channels)";
        return false;
    }
    if (cfg_.in_channel_1based > cfg_.input_device.input_channels) {
        err_msg = "Requested --in-ch " + std::to_string(cfg_.in_channel_1based) +
                  " exceeds device input channels (" +
                  std::to_string(cfg_.input_device.input_channels) + ")";
        return false;
    }
    has_primary_ = !cfg_.no_primary_out && !cfg_.midi_only;
    if (!has_primary_ && !cfg_.aux_output_device.has_value() && !cfg_.midi_only) {
        err_msg = "Cannot use --no-primary-out without --aux-out (or pass --midi-only with --midi-out)";
        return false;
    }
    if (has_primary_ && (cfg_.output_device.id == 0 || cfg_.output_device.output_channels == 0)) {
        err_msg = "Invalid primary output device (no output channels)";
        return false;
    }
    if (has_primary_ && cfg_.out_channel_1based > 1 &&
        cfg_.out_channel_1based + 1 > cfg_.output_device.output_channels) {
        err_msg = "Requested --out-ch " + std::to_string(cfg_.out_channel_1based) +
                  " needs 2 channels but device has only " +
                  std::to_string(cfg_.output_device.output_channels);
        return false;
    }
    if (cfg_.aux_output_device.has_value() &&
        (cfg_.aux_output_device->id == 0 || cfg_.aux_output_device->output_channels == 0)) {
        err_msg = "Invalid auxiliary output device (no output channels)";
        return false;
    }

    mach_timebase_info_data_t tb{};
    mach_timebase_info(&tb);
    mach_ns_per_tick_ = (tb.denom != 0) ? (static_cast<double>(tb.numer) / static_cast<double>(tb.denom)) : 1.0;

    AudioComponent comp = find_auhal_component();
    if (comp == nullptr) {
        err_msg = "Unable to find CoreAudio HALOutput AudioUnit";
        return false;
    }

    // 1. Configure Input AUHAL (EnableIO=1 Bus 1, EnableIO=0 Bus 0)
    if (AudioComponentInstanceNew(comp, &in_unit_) != noErr || in_unit_ == nullptr) {
        err_msg = "Failed to instantiate input AUHAL";
        cleanup_units();
        return false;
    }

    UInt32 enable = 1;
    UInt32 disable = 0;
    if (AudioUnitSetProperty(in_unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &enable, sizeof(enable)) != noErr ||
        AudioUnitSetProperty(in_unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &disable, sizeof(disable)) != noErr) {
        err_msg = "Failed to configure EnableIO on input AUHAL";
        cleanup_units();
        return false;
    }

    AudioDeviceID in_id = cfg_.input_device.id;
    if (AudioUnitSetProperty(in_unit_, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &in_id, sizeof(in_id)) != noErr) {
        err_msg = "Failed to bind input device to AUHAL";
        cleanup_units();
        return false;
    }

    if (!cfg_.follow_clock) {
        try_set_device_sample_rate(cfg_.input_device, cfg_.sample_rate);
    }
    try_set_device_buffer_frames(in_id, cfg_.buffer_frames);

    UInt32 max_frames = static_cast<UInt32>(kMaxBlockFrames);
    if (AudioUnitSetProperty(in_unit_, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &max_frames, sizeof(max_frames)) != noErr) {
        err_msg = "Failed to set MaximumFramesPerSlice on input AUHAL";
        cleanup_units();
        return false;
    }

    AudioStreamBasicDescription hw_in_asbd{};
    UInt32 asbd_size = sizeof(hw_in_asbd);
    if (AudioUnitGetProperty(in_unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 1, &hw_in_asbd, &asbd_size) != noErr) {
        hw_in_asbd.mSampleRate = read_device_nominal_sr(in_id, cfg_.sample_rate);
        hw_in_asbd.mChannelsPerFrame = cfg_.input_device.input_channels;
    }

    in_channels_ = std::max<uint32_t>(1, hw_in_asbd.mChannelsPerFrame > 0 ? hw_in_asbd.mChannelsPerFrame : cfg_.input_device.input_channels);
    selected_in_ch_ = cfg_.in_channel_1based;
    const double negotiated_in_sr = (hw_in_asbd.mSampleRate > 0.0) ? hw_in_asbd.mSampleRate : read_device_nominal_sr(in_id, cfg_.sample_rate);
    const AudioStreamBasicDescription client_in_asbd = make_noninterleaved_f32_asbd(negotiated_in_sr, in_channels_);
    if (AudioUnitSetProperty(in_unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &client_in_asbd, sizeof(client_in_asbd)) != noErr) {
        err_msg = "Failed to set client Float32 stream format on input AUHAL";
        cleanup_units();
        return false;
    }

    AURenderCallbackStruct in_cb{&AuhalEngine::input_callback, this};
    if (AudioUnitSetProperty(in_unit_, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 0, &in_cb, sizeof(in_cb)) != noErr) {
        err_msg = "Failed to register input AUHAL callback";
        cleanup_units();
        return false;
    }

    if (AudioUnitInitialize(in_unit_) != noErr) {
        err_msg = "Failed to initialize input AUHAL (check macOS Microphone permission in System Settings -> Privacy & Security -> Microphone)";
        cleanup_units();
        return false;
    }

    AudioStreamBasicDescription actual_in_asbd{};
    asbd_size = sizeof(actual_in_asbd);
    if (AudioUnitGetProperty(in_unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &actual_in_asbd, &asbd_size) == noErr &&
        actual_in_asbd.mSampleRate > 0.0) {
        actual_in_sr_ = actual_in_asbd.mSampleRate;
        if (actual_in_asbd.mChannelsPerFrame > 0) {
            in_channels_ = actual_in_asbd.mChannelsPerFrame;
        }
    } else {
        actual_in_sr_ = read_device_nominal_sr(in_id, cfg_.sample_rate);
    }
    actual_in_frames_ = read_device_buffer_frames(in_id, cfg_.buffer_frames);

    engine_sr_ = (cfg_.follow_clock || std::abs(actual_in_sr_ - cfg_.sample_rate) > 0.5)
                     ? actual_in_sr_
                     : cfg_.sample_rate;

    // 2. Configure Primary & Optional Auxiliary Output AUHALs
    auto setup_output_unit = [&](OutputStream& out,
                                 const AudioDeviceInfo& dev,
                                 AURenderCallback cb_proc,
                                 bool use_stems,
                                 const char* label) -> bool {
        out.device_id = dev.id;
        out.stems_mode = use_stems;
        if (AudioComponentInstanceNew(comp, &out.unit) != noErr || out.unit == nullptr) {
            err_msg = std::string("Failed to instantiate ") + label + " AUHAL";
            return false;
        }
        if (AudioUnitSetProperty(out.unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &enable, sizeof(enable)) != noErr ||
            AudioUnitSetProperty(out.unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &disable, sizeof(disable)) != noErr) {
            err_msg = std::string("Failed to configure EnableIO on ") + label + " AUHAL";
            return false;
        }
        AudioDeviceID out_id = dev.id;
        if (AudioUnitSetProperty(out.unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &out_id, sizeof(out_id)) != noErr) {
            err_msg = std::string("Failed to bind ") + label + " device to AUHAL";
            return false;
        }

        if (out_id != in_id) {
            if (!cfg_.follow_clock) {
                try_set_device_sample_rate(dev, cfg_.sample_rate);
            }
            try_set_device_buffer_frames(out_id, cfg_.buffer_frames);
        }

        if (AudioUnitSetProperty(out.unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &max_frames, sizeof(max_frames)) != noErr) {
            err_msg = std::string("Failed to set MaximumFramesPerSlice on ") + label + " AUHAL";
            return false;
        }

        AudioStreamBasicDescription hw_out_asbd{};
        UInt32 out_asbd_size = sizeof(hw_out_asbd);
        if (AudioUnitGetProperty(out.unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &hw_out_asbd, &out_asbd_size) != noErr) {
            hw_out_asbd.mSampleRate = read_device_nominal_sr(out_id, cfg_.sample_rate);
            hw_out_asbd.mChannelsPerFrame = dev.output_channels;
        }

        out.channels = std::max<uint32_t>(1, hw_out_asbd.mChannelsPerFrame > 0 ? hw_out_asbd.mChannelsPerFrame : dev.output_channels);
        const double negotiated_out_sr = (hw_out_asbd.mSampleRate > 0.0) ? hw_out_asbd.mSampleRate : read_device_nominal_sr(out_id, cfg_.sample_rate);
        const AudioStreamBasicDescription client_out_asbd = make_noninterleaved_f32_asbd(negotiated_out_sr, out.channels);
        if (AudioUnitSetProperty(out.unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &client_out_asbd, sizeof(client_out_asbd)) != noErr) {
            err_msg = std::string("Failed to set client Float32 stream format on ") + label + " AUHAL";
            return false;
        }

        AURenderCallbackStruct out_cb{cb_proc, this};
        if (AudioUnitSetProperty(out.unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &out_cb, sizeof(out_cb)) != noErr) {
            err_msg = std::string("Failed to register ") + label + " render callback";
            return false;
        }

        if (AudioUnitInitialize(out.unit) != noErr) {
            err_msg = std::string("Failed to initialize ") + label + " AUHAL";
            return false;
        }

        AudioStreamBasicDescription actual_out_asbd{};
        out_asbd_size = sizeof(actual_out_asbd);
        if (AudioUnitGetProperty(out.unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &actual_out_asbd, &out_asbd_size) == noErr &&
            actual_out_asbd.mSampleRate > 0.0) {
            out.actual_sr = actual_out_asbd.mSampleRate;
            if (actual_out_asbd.mChannelsPerFrame > 0) {
                out.channels = actual_out_asbd.mChannelsPerFrame;
            }
        } else {
            out.actual_sr = read_device_nominal_sr(out_id, cfg_.sample_rate);
        }
        out.actual_frames = read_device_buffer_frames(out_id, cfg_.buffer_frames);

        const size_t block_frames = std::max<size_t>(actual_in_frames_, 1);
        const size_t out_frames_in_engine = static_cast<size_t>(std::ceil(
            static_cast<double>(out.actual_frames) * (engine_sr_ / out.actual_sr)));
        out.target_prefill = std::max<size_t>(2 * block_frames, out_frames_in_engine + block_frames);
        out.target_prefill = std::min<size_t>(out.target_prefill, kRingCapacity / 2);

        out.ring.clear();
        out.stem_ring.clear();
        out.resampler.configure(engine_sr_, out.actual_sr, out.target_prefill);
        out.scratch.assign(kMaxBlockFrames, StereoSample{});
        out.stem_scratch.assign(kMaxBlockFrames, StemOutputs{});
        out.callbacks.store(0, std::memory_order_relaxed);
        out.rt_underruns = 0;
        out.underruns.store(0, std::memory_order_relaxed);
        out.overruns.store(0, std::memory_order_relaxed);
        return true;
    };

    if (has_primary_) {
        primary_.start_ch_0based = (cfg_.out_channel_1based >= 1) ? (cfg_.out_channel_1based - 1) : 0;
        if (!setup_output_unit(primary_, cfg_.output_device, &AuhalEngine::primary_render_callback, false, "primary output")) {
            cleanup_units();
            return false;
        }
    } else {
        primary_.device_id = 0;
        primary_.actual_sr = 0.0;
        primary_.actual_frames = 0;
        primary_.target_prefill = 0;
        primary_.ring.clear();
        primary_.callbacks.store(0, std::memory_order_relaxed);
    }

    has_aux_ = cfg_.aux_output_device.has_value();
    aux_stems_ = has_aux_ && cfg_.stems_mode;
    if (has_aux_) {
        aux_.start_ch_0based = (cfg_.stem_start_ch_1based >= 1) ? (cfg_.stem_start_ch_1based - 1) : 0;
        aux_.stem_layout = cfg_.stem_layout;
        if (!setup_output_unit(aux_, *cfg_.aux_output_device, &AuhalEngine::aux_render_callback, aux_stems_, "auxiliary output")) {
            cleanup_units();
            return false;
        }
    }

    clock_mismatch_ = (has_primary_ && std::abs(primary_.actual_sr - actual_in_sr_) > 1.0) ||
                      (has_aux_ && std::abs(aux_.actual_sr - actual_in_sr_) > 1.0);

    // 3. Configure DSP engine and pre-allocate all RT scratch buffers before AudioOutputUnitStart
    EngineConfig dsp_cfg = cfg_.dsp_config;
    dsp_cfg.sample_rate = static_cast<float>(engine_sr_);
    dsp_cfg.dry_mix = cfg_.dry_mix;
    dsp_engine_.configure(dsp_cfg);

    rt_bypass_.store(dsp_cfg.bypass, std::memory_order_relaxed);
    rt_bypass_mode_.store(static_cast<int>(dsp_cfg.bypass_mode), std::memory_order_relaxed);
    rt_perc_mute_.store(dsp_cfg.perc_mute, std::memory_order_relaxed);
    rt_tonal_mute_.store(dsp_cfg.tonal_mute, std::memory_order_relaxed);
    rt_tonal_only_.store(dsp_cfg.tonal_only, std::memory_order_relaxed);
    rt_perc_only_.store(dsp_cfg.perc_only, std::memory_order_relaxed);
    rt_allow_overlap_.store(dsp_cfg.allow_overlap, std::memory_order_relaxed);
    rt_dry_mix_.store(dsp_cfg.dry_mix, std::memory_order_relaxed);
    rt_input_gain_.store(dsp_cfg.input_gain, std::memory_order_relaxed);
    rt_output_trim_.store(dsp_cfg.output_trim, std::memory_order_relaxed);
    rt_perc_level_.store(dsp_cfg.perc_level, std::memory_order_relaxed);
    rt_tonal_level_.store(dsp_cfg.tonal_level, std::memory_order_relaxed);
    rt_sub_level_.store(dsp_cfg.sub_level, std::memory_order_relaxed);
    rt_voice_.store(static_cast<int>(dsp_cfg.voice), std::memory_order_relaxed);
    rt_formant_shift_.store(dsp_cfg.formant_shift, std::memory_order_relaxed);
    rt_resonator_q_.store(dsp_cfg.resonator_q_scale, std::memory_order_relaxed);
    rt_breath_gain_.store(dsp_cfg.breath_gain, std::memory_order_relaxed);
    rt_breath_bypass_.store(dsp_cfg.breath_bypass, std::memory_order_relaxed);
    rt_drone_hz_.store(dsp_cfg.drone_hz, std::memory_order_relaxed);
    rt_drone_level_.store(dsp_cfg.drone_level, std::memory_order_relaxed);
    rt_drone_ratio_.store(dsp_cfg.drone_ratio, std::memory_order_relaxed);
    seen_drone_gen_ = rt_drone_gen_.load(std::memory_order_relaxed);
    rt_gate_db_.store(dsp_cfg.noise_gate_db, std::memory_order_relaxed);
    rt_hpf_hz_.store(dsp_cfg.wind_hpf_hz, std::memory_order_relaxed);
    seen_cond_gen_ = rt_cond_gen_.load(std::memory_order_relaxed);
    rt_perc_thresh_.store(dsp_cfg.perc_thresh_scale, std::memory_order_relaxed);
    rt_kick_thresh_.store(dsp_cfg.kick_thresh_scale, std::memory_order_relaxed);
    rt_snare_thresh_.store(dsp_cfg.snare_thresh_scale, std::memory_order_relaxed);
    rt_hat_thresh_.store(dsp_cfg.hat_thresh_scale, std::memory_order_relaxed);
    rt_perc_cooldown_ms_.store(dsp_cfg.perc_cooldown_ms, std::memory_order_relaxed);
    seen_thresh_gen_ = rt_thresh_gen_.load(std::memory_order_relaxed);
    rt_kick_hz_.store(dsp_cfg.kick_freq_hz, std::memory_order_relaxed);
    rt_kick_decay_ms_.store(dsp_cfg.kick_decay_ms, std::memory_order_relaxed);
    rt_snare_hz_.store(dsp_cfg.snare_freq_hz, std::memory_order_relaxed);
    rt_snare_decay_ms_.store(dsp_cfg.snare_decay_ms, std::memory_order_relaxed);
    rt_hat_decay_ms_.store(dsp_cfg.hat_decay_ms, std::memory_order_relaxed);
    seen_tuning_gen_ = rt_tuning_gen_.load(std::memory_order_relaxed);
    rt_tonal_enter_db_.store(dsp_cfg.tonal_enter_db, std::memory_order_relaxed);
    rt_tonal_exit_db_.store(dsp_cfg.tonal_exit_db, std::memory_order_relaxed);
    rt_voicing_d_prime_.store(dsp_cfg.voicing_d_prime_exit, std::memory_order_relaxed);
    seen_tonal_gen_ = rt_tonal_gen_.load(std::memory_order_relaxed);
    rt_min_f0_hz_.store(dsp_cfg.min_f0_hz, std::memory_order_relaxed);
    rt_max_f0_hz_.store(dsp_cfg.max_f0_hz, std::memory_order_relaxed);
    seen_f0_gen_ = rt_f0_gen_.load(std::memory_order_relaxed);

    mono_scratch_.assign(kMaxBlockFrames, 0.0f);
    stereo_sample_scratch_.assign(kMaxBlockFrames, StereoSample{});
    stem_sample_scratch_.assign(kMaxBlockFrames, StemOutputs{});
    auhal_in_storage_.assign(static_cast<size_t>(in_channels_) * kMaxBlockFrames, 0.0f);
    const size_t abl_bytes = offsetof(AudioBufferList, mBuffers) + static_cast<size_t>(in_channels_) * sizeof(AudioBuffer);
    auhal_in_abl_bytes_.assign(abl_bytes, 0);

    enable_midi_events_ = cfg_.enable_midi_events;
    midi_ring_.clear();
    midi_tonal_active_ = false;
    midi_tonal_note_ = 0;
    kick_note_off_rem_ = 0;
    snare_note_off_rem_ = 0;
    hat_note_off_rem_ = 0;
    midi_cc_decim_ = 0;

    enable_record_ring_ = cfg_.enable_record_ring;
    record_ring_.clear();

    primary_.chime_pos = 0;
    primary_.chime_len = (has_primary_ && cfg_.ready_chime)
                             ? static_cast<size_t>(std::lround(0.09 * primary_.actual_sr))
                             : 0;
    aux_.chime_pos = 0;
    aux_.chime_len = 0;

    input_callbacks_.store(0, std::memory_order_relaxed);
    max_callback_ns_.store(0, std::memory_order_relaxed);
    total_callback_ns_.store(0, std::memory_order_relaxed);
    peak_abs_.store(0.0f, std::memory_order_relaxed);
    in_rms_.store(0.0f, std::memory_order_relaxed);
    in_raw_peak_abs_.store(0.0f, std::memory_order_relaxed);
    in_clean_rms_.store(0.0f, std::memory_order_relaxed);
    in_clean_peak_abs_.store(0.0f, std::memory_order_relaxed);
    gate_gain_.store(1.0f, std::memory_order_relaxed);
    gr_db_.store(0.0f, std::memory_order_relaxed);
    out_rms_.store(0.0f, std::memory_order_relaxed);
    out_peak_abs_.store(0.0f, std::memory_order_relaxed);
    const uint64_t start_ns = static_cast<uint64_t>(static_cast<double>(mach_absolute_time()) * mach_ns_per_tick_);
    last_in_cb_ns_.store(start_ns, std::memory_order_relaxed);
    consecutive_render_errs_ = 0;
    rt_output_non_finite_ = 0;
    non_finite_count_.store(0, std::memory_order_relaxed);
    clipped_count_.store(0, std::memory_order_relaxed);
    kick_count_.store(0, std::memory_order_relaxed);
    snare_count_.store(0, std::memory_order_relaxed);
    hat_count_.store(0, std::memory_order_relaxed);
    last_f0_hz_.store(0.0f, std::memory_order_relaxed);
    last_f1_hz_.store(0.0f, std::memory_order_relaxed);
    last_f2_hz_.store(0.0f, std::memory_order_relaxed);
    last_voiced_.store(false, std::memory_order_relaxed);

    install_listeners();
    running_.store(true, std::memory_order_release);

    if (has_primary_ && AudioOutputUnitStart(primary_.unit) != noErr) {
        err_msg = "Failed to start primary output AUHAL";
        stop();
        return false;
    }
    if (has_aux_ && AudioOutputUnitStart(aux_.unit) != noErr) {
        err_msg = "Failed to start auxiliary output AUHAL";
        stop();
        return false;
    }
    if (AudioOutputUnitStart(in_unit_) != noErr) {
        err_msg = "Failed to start input AUHAL";
        stop();
        return false;
    }

    return true;
}

void AuhalEngine::stop() {
    running_.store(false, std::memory_order_release);
    remove_listeners();
    cleanup_units();
}

void AuhalEngine::cleanup_units() {
    if (in_unit_ != nullptr) {
        AudioOutputUnitStop(in_unit_);
        AudioUnitUninitialize(in_unit_);
        AudioComponentInstanceDispose(in_unit_);
        in_unit_ = nullptr;
    }
    if (primary_.unit != nullptr) {
        AudioOutputUnitStop(primary_.unit);
        AudioUnitUninitialize(primary_.unit);
        AudioComponentInstanceDispose(primary_.unit);
        primary_.unit = nullptr;
    }
    if (aux_.unit != nullptr) {
        AudioOutputUnitStop(aux_.unit);
        AudioUnitUninitialize(aux_.unit);
        AudioComponentInstanceDispose(aux_.unit);
        aux_.unit = nullptr;
    }
    has_aux_ = false;
    aux_stems_ = false;
}

std::vector<MidiEvent> AuhalEngine::active_note_offs() const {
    std::vector<MidiEvent> out;
    if (!enable_midi_events_) {
        return out;
    }
    const uint8_t drum_ch = cfg_.midi_out.drum_channel & 0x0Fu;
    const uint8_t tonal_ch = cfg_.midi_out.tonal_channel & 0x0Fu;
    if (midi_tonal_active_) {
        out.push_back(MidiEvent{MidiEventType::NoteOff, tonal_ch, midi_tonal_note_, 0});
    }
    if (kick_note_off_rem_ > 0) {
        out.push_back(MidiEvent{MidiEventType::NoteOff, drum_ch, cfg_.midi_out.kick_note, 0});
    }
    if (snare_note_off_rem_ > 0) {
        out.push_back(MidiEvent{MidiEventType::NoteOff, drum_ch, cfg_.midi_out.snare_note, 0});
    }
    if (hat_note_off_rem_ > 0) {
        out.push_back(MidiEvent{MidiEventType::NoteOff, drum_ch, cfg_.midi_out.hat_note, 0});
    }
    return out;
}

bool AuhalEngine::is_stalled(uint32_t watchdog_ms) const noexcept {
    if (watchdog_ms == 0 || !running_.load(std::memory_order_acquire)) {
        return false;
    }
    const uint64_t last_ns = last_in_cb_ns_.load(std::memory_order_relaxed);
    if (last_ns == 0) return false;
    const uint64_t now_ns = static_cast<uint64_t>(static_cast<double>(mach_absolute_time()) * mach_ns_per_tick_);
    if (now_ns <= last_ns) return false;
    return (now_ns - last_ns) > static_cast<uint64_t>(watchdog_ms) * 1000000ULL;
}

AuhalStats AuhalEngine::snapshot_stats() const noexcept {
    AuhalStats s;
    s.engine_sr = engine_sr_;
    s.actual_in_sr = actual_in_sr_;
    s.actual_out_sr = has_primary_ ? primary_.actual_sr : 0.0;
    s.actual_aux_sr = has_aux_ ? aux_.actual_sr : 0.0;
    s.actual_in_frames = actual_in_frames_;
    s.actual_out_frames = has_primary_ ? primary_.actual_frames : 0;
    s.actual_aux_frames = has_aux_ ? aux_.actual_frames : 0;
    s.target_prefill_primary = has_primary_ ? primary_.target_prefill : 0;
    s.target_prefill_aux = has_aux_ ? aux_.target_prefill : 0;
    s.has_primary = has_primary_;
    s.clock_mismatch = clock_mismatch_;
    s.input_callbacks = input_callbacks_.load(std::memory_order_relaxed);
    s.output_callbacks = has_primary_ ? primary_.callbacks.load(std::memory_order_relaxed) : 0;
    s.aux_callbacks = has_aux_ ? aux_.callbacks.load(std::memory_order_relaxed) : 0;
    s.primary_underruns = has_primary_ ? primary_.underruns.load(std::memory_order_relaxed) : 0;
    s.primary_overruns = has_primary_ ? primary_.overruns.load(std::memory_order_relaxed) : 0;
    s.aux_underruns = has_aux_ ? aux_.underruns.load(std::memory_order_relaxed) : 0;
    s.aux_overruns = has_aux_ ? aux_.overruns.load(std::memory_order_relaxed) : 0;
    const uint64_t max_ns = max_callback_ns_.load(std::memory_order_relaxed);
    const uint64_t total_ns = total_callback_ns_.load(std::memory_order_relaxed);
    s.max_callback_ms = static_cast<double>(max_ns) * 1e-6;
    s.avg_callback_ms = (s.input_callbacks > 0)
                            ? (static_cast<double>(total_ns) / static_cast<double>(s.input_callbacks)) * 1e-6
                            : 0.0;
    s.peak_abs = peak_abs_.load(std::memory_order_relaxed);
    s.in_rms = in_rms_.load(std::memory_order_relaxed);
    s.in_raw_peak_abs = in_raw_peak_abs_.load(std::memory_order_relaxed);
    s.in_clean_rms = in_clean_rms_.load(std::memory_order_relaxed);
    s.in_clean_peak_abs = in_clean_peak_abs_.load(std::memory_order_relaxed);
    s.gate_gain = gate_gain_.load(std::memory_order_relaxed);
    s.gr_db = gr_db_.load(std::memory_order_relaxed);
    s.out_rms = out_rms_.load(std::memory_order_relaxed);
    s.out_peak_abs = out_peak_abs_.load(std::memory_order_relaxed);
    s.non_finite_count = non_finite_count_.load(std::memory_order_relaxed);
    s.clipped_count = clipped_count_.load(std::memory_order_relaxed);
    s.kick_count = kick_count_.load(std::memory_order_relaxed);
    s.snare_count = snare_count_.load(std::memory_order_relaxed);
    s.hat_count = hat_count_.load(std::memory_order_relaxed);
    s.last_f0_hz = last_f0_hz_.load(std::memory_order_relaxed);
    s.last_f1_hz = last_f1_hz_.load(std::memory_order_relaxed);
    s.last_f2_hz = last_f2_hz_.load(std::memory_order_relaxed);
    s.last_voiced = last_voiced_.load(std::memory_order_relaxed);
    s.device_lost = device_lost_.load(std::memory_order_relaxed);
    s.sample_rate_changed = sr_changed_.load(std::memory_order_relaxed);
    return s;
}

OSStatus AuhalEngine::input_callback(void* in_ref_con,
                                     AudioUnitRenderActionFlags* io_action_flags,
                                     const AudioTimeStamp* in_time_stamp,
                                     UInt32 in_bus_number,
                                     UInt32 in_number_frames,
                                     AudioBufferList* /*io_data*/) {
    auto* self = static_cast<AuhalEngine*>(in_ref_con);
    return (self != nullptr)
               ? self->handle_input(io_action_flags, in_time_stamp, in_bus_number, in_number_frames)
               : noErr;
}

OSStatus AuhalEngine::primary_render_callback(void* in_ref_con,
                                              AudioUnitRenderActionFlags* io_action_flags,
                                              const AudioTimeStamp* /*in_time_stamp*/,
                                              UInt32 /*in_bus_number*/,
                                              UInt32 in_number_frames,
                                              AudioBufferList* io_data) {
    auto* self = static_cast<AuhalEngine*>(in_ref_con);
    return (self != nullptr) ? handle_output(self->primary_, io_action_flags, in_number_frames, io_data) : noErr;
}

OSStatus AuhalEngine::aux_render_callback(void* in_ref_con,
                                          AudioUnitRenderActionFlags* io_action_flags,
                                          const AudioTimeStamp* /*in_time_stamp*/,
                                          UInt32 /*in_bus_number*/,
                                          UInt32 in_number_frames,
                                          AudioBufferList* io_data) {
    auto* self = static_cast<AuhalEngine*>(in_ref_con);
    return (self != nullptr) ? handle_output(self->aux_, io_action_flags, in_number_frames, io_data) : noErr;
}

OSStatus AuhalEngine::handle_input(AudioUnitRenderActionFlags* io_action_flags,
                                   const AudioTimeStamp* in_time_stamp,
                                   UInt32 in_bus_number,
                                   UInt32 in_number_frames) noexcept {
    disable_denormals_rt();
    if (!running_.load(std::memory_order_acquire) || in_unit_ == nullptr) {
        return noErr;
    }
    if (in_number_frames == 0 || in_number_frames > kMaxBlockFrames) {
        return noErr;
    }

    const uint64_t t0 = mach_absolute_time();

    auto* abl = reinterpret_cast<AudioBufferList*>(auhal_in_abl_bytes_.data());
    abl->mNumberBuffers = in_channels_;
    for (uint32_t c = 0; c < in_channels_; ++c) {
        abl->mBuffers[c].mNumberChannels = 1;
        abl->mBuffers[c].mDataByteSize = in_number_frames * sizeof(float);
        abl->mBuffers[c].mData = auhal_in_storage_.data() + static_cast<size_t>(c) * kMaxBlockFrames;
    }

    const OSStatus err = AudioUnitRender(in_unit_, io_action_flags, in_time_stamp, in_bus_number, in_number_frames, abl);
    if (err != noErr) {
        if (++consecutive_render_errs_ >= 16) {
            device_lost_.store(true, std::memory_order_release);
        }
        return err;
    }
    consecutive_render_errs_ = 0;

    // Apply lock-free runtime parameter updates at block boundary.
    dsp_engine_.set_bypass(rt_bypass_.load(std::memory_order_relaxed));
    dsp_engine_.set_bypass_mode(rt_bypass_mode_.load(std::memory_order_relaxed) == 1
                                    ? BypassMode::MuteWet
                                    : BypassMode::Dry);
    dsp_engine_.set_perc_mute(rt_perc_mute_.load(std::memory_order_relaxed));
    dsp_engine_.set_tonal_mute(rt_tonal_mute_.load(std::memory_order_relaxed));
    dsp_engine_.set_tonal_only(rt_tonal_only_.load(std::memory_order_relaxed));
    dsp_engine_.set_perc_only(rt_perc_only_.load(std::memory_order_relaxed));
    dsp_engine_.set_allow_overlap(rt_allow_overlap_.load(std::memory_order_relaxed));
    dsp_engine_.set_dry_mix(rt_dry_mix_.load(std::memory_order_relaxed));
    dsp_engine_.set_input_gain(rt_input_gain_.load(std::memory_order_relaxed));
    dsp_engine_.set_output_trim(rt_output_trim_.load(std::memory_order_relaxed));
    dsp_engine_.set_perc_level(rt_perc_level_.load(std::memory_order_relaxed));
    dsp_engine_.set_tonal_level(rt_tonal_level_.load(std::memory_order_relaxed));
    dsp_engine_.set_sub_level(rt_sub_level_.load(std::memory_order_relaxed));
    dsp_engine_.set_voice(static_cast<SynthVoice>(std::clamp(rt_voice_.load(std::memory_order_relaxed), 0, 4)));
    dsp_engine_.set_formant_shift(rt_formant_shift_.load(std::memory_order_relaxed));
    dsp_engine_.set_resonator_q_scale(rt_resonator_q_.load(std::memory_order_relaxed));
    dsp_engine_.set_breath_gain(rt_breath_gain_.load(std::memory_order_relaxed));
    dsp_engine_.set_breath_bypass(rt_breath_bypass_.load(std::memory_order_relaxed));

    const uint32_t dgen = rt_drone_gen_.load(std::memory_order_acquire);
    if (dgen != seen_drone_gen_) {
        seen_drone_gen_ = dgen;
        dsp_engine_.set_drone(rt_drone_hz_.load(std::memory_order_relaxed),
                              rt_drone_level_.load(std::memory_order_relaxed),
                              rt_drone_ratio_.load(std::memory_order_relaxed));
    }
    const uint32_t cgen = rt_cond_gen_.load(std::memory_order_acquire);
    if (cgen != seen_cond_gen_) {
        seen_cond_gen_ = cgen;
        dsp_engine_.set_noise_gate_db(rt_gate_db_.load(std::memory_order_relaxed));
        dsp_engine_.set_wind_hpf_hz(rt_hpf_hz_.load(std::memory_order_relaxed));
    }
    const uint32_t thgen = rt_thresh_gen_.load(std::memory_order_acquire);
    if (thgen != seen_thresh_gen_) {
        seen_thresh_gen_ = thgen;
        dsp_engine_.set_perc_thresh(rt_perc_thresh_.load(std::memory_order_relaxed),
                                    rt_kick_thresh_.load(std::memory_order_relaxed),
                                    rt_snare_thresh_.load(std::memory_order_relaxed),
                                    rt_hat_thresh_.load(std::memory_order_relaxed));
        dsp_engine_.set_perc_cooldown_ms(rt_perc_cooldown_ms_.load(std::memory_order_relaxed));
    }
    const uint32_t tugen = rt_tuning_gen_.load(std::memory_order_acquire);
    if (tugen != seen_tuning_gen_) {
        seen_tuning_gen_ = tugen;
        dsp_engine_.set_drum_tuning(rt_kick_hz_.load(std::memory_order_relaxed),
                                    rt_kick_decay_ms_.load(std::memory_order_relaxed),
                                    rt_snare_hz_.load(std::memory_order_relaxed),
                                    rt_snare_decay_ms_.load(std::memory_order_relaxed),
                                    rt_hat_decay_ms_.load(std::memory_order_relaxed));
    }
    const uint32_t tongen = rt_tonal_gen_.load(std::memory_order_acquire);
    if (tongen != seen_tonal_gen_) {
        seen_tonal_gen_ = tongen;
        dsp_engine_.set_tonal_thresholds_db(rt_tonal_enter_db_.load(std::memory_order_relaxed),
                                            rt_tonal_exit_db_.load(std::memory_order_relaxed));
        dsp_engine_.set_voicing_d_prime_exit(rt_voicing_d_prime_.load(std::memory_order_relaxed));
    }
    const uint32_t f0gen = rt_f0_gen_.load(std::memory_order_acquire);
    if (f0gen != seen_f0_gen_) {
        seen_f0_gen_ = f0gen;
        dsp_engine_.set_f0_range(rt_min_f0_hz_.load(std::memory_order_relaxed),
                                 rt_max_f0_hz_.load(std::memory_order_relaxed));
    }

    const size_t frames = static_cast<size_t>(in_number_frames);
    float in_sum_sq = 0.0f;
    float in_raw_peak = 0.0f;
    if (selected_in_ch_ >= 1 && selected_in_ch_ <= in_channels_) {
        const auto* ch_ptr = static_cast<const float*>(abl->mBuffers[selected_in_ch_ - 1].mData);
        for (size_t i = 0; i < frames; ++i) {
            const float v = std::isfinite(ch_ptr[i]) ? ch_ptr[i] : 0.0f;
            mono_scratch_[i] = v;
            in_sum_sq += v * v;
            in_raw_peak = std::max(in_raw_peak, std::abs(v));
        }
    } else {
        const float inv_ch = 1.0f / static_cast<float>(in_channels_);
        for (size_t i = 0; i < frames; ++i) {
            float sum = 0.0f;
            for (uint32_t c = 0; c < in_channels_; ++c) {
                const auto* ch_ptr = static_cast<const float*>(abl->mBuffers[c].mData);
                const float v = ch_ptr[i];
                sum += std::isfinite(v) ? v : 0.0f;
            }
            const float m = sum * inv_ch;
            mono_scratch_[i] = m;
            in_sum_sq += m * m;
            in_raw_peak = std::max(in_raw_peak, std::abs(m));
        }
    }

    float block_peak = 0.0f;
    float in_clean_sum_sq = 0.0f;
    float in_clean_peak = 0.0f;
    float block_gr_db = 0.0f;
    float out_sum_sq = 0.0f;
    uint64_t block_non_finite = 0;
    uint64_t block_kicks = 0;
    uint64_t block_snares = 0;
    uint64_t block_hats = 0;

    const int gate_off_frames = static_cast<int>(0.025 * engine_sr_);
    const uint8_t drum_ch = cfg_.midi_out.drum_channel & 0x0Fu;
    const uint8_t tonal_ch = cfg_.midi_out.tonal_channel & 0x0Fu;
    const float retrigger_st = std::clamp(cfg_.midi_out.retrigger_semitones, 0.5f, 12.0f);

    for (size_t i = 0; i < frames; ++i) {
        StemOutputs st{};
        StereoSample s = dsp_engine_.process_sample_stems(mono_scratch_[i], st);
        const float xc = dsp_engine_.last_x_clean();
        in_clean_sum_sq += xc * xc;
        in_clean_peak = std::max(in_clean_peak, std::abs(xc));
        block_gr_db = std::min(block_gr_db, dsp_engine_.last_gr_db());
        if (!std::isfinite(s.l)) {
            ++block_non_finite;
            s.l = 0.0f;
        }
        if (!std::isfinite(s.r)) {
            ++block_non_finite;
            s.r = 0.0f;
        }
        st.mix = s;
        block_peak = std::max(block_peak, std::max(std::abs(s.l), std::abs(s.r)));
        out_sum_sq += 0.5f * (s.l * s.l + s.r * s.r);
        stereo_sample_scratch_[i] = s;
        if (aux_stems_) {
            stem_sample_scratch_[i] = st;
        }

        const auto& pf = dsp_engine_.last_percussion();
        if (pf.triggered) {
            const uint8_t vel = static_cast<uint8_t>(std::clamp(std::lround(pf.velocity * 127.0f), 1L, 127L));
            if (pf.drum == DrumClass::Kick) {
                ++block_kicks;
                if (enable_midi_events_) {
                    midi_ring_.push(MidiEvent{MidiEventType::NoteOn, drum_ch, cfg_.midi_out.kick_note, vel});
                    kick_note_off_rem_ = gate_off_frames;
                }
            } else if (pf.drum == DrumClass::Snare) {
                ++block_snares;
                if (enable_midi_events_) {
                    midi_ring_.push(MidiEvent{MidiEventType::NoteOn, drum_ch, cfg_.midi_out.snare_note, vel});
                    snare_note_off_rem_ = gate_off_frames;
                }
            } else if (pf.drum == DrumClass::HiHat) {
                ++block_hats;
                if (enable_midi_events_) {
                    midi_ring_.push(MidiEvent{MidiEventType::NoteOn, drum_ch, cfg_.midi_out.hat_note, vel});
                    hat_note_off_rem_ = gate_off_frames;
                }
            }
        }

        if (enable_midi_events_) {
            if (kick_note_off_rem_ > 0 && --kick_note_off_rem_ == 0) {
                midi_ring_.push(MidiEvent{MidiEventType::NoteOff, drum_ch, cfg_.midi_out.kick_note, 0});
            }
            if (snare_note_off_rem_ > 0 && --snare_note_off_rem_ == 0) {
                midi_ring_.push(MidiEvent{MidiEventType::NoteOff, drum_ch, cfg_.midi_out.snare_note, 0});
            }
            if (hat_note_off_rem_ > 0 && --hat_note_off_rem_ == 0) {
                midi_ring_.push(MidiEvent{MidiEventType::NoteOff, drum_ch, cfg_.midi_out.hat_note, 0});
            }
        }
    }

    const auto& tf = dsp_engine_.last_tonal();
    const bool tonal_midi_enabled = enable_midi_events_ &&
                                    !dsp_engine_.config().perc_only &&
                                    !dsp_engine_.config().bypass &&
                                    !dsp_engine_.config().tonal_mute;
    if (enable_midi_events_) {
        if ((!tonal_midi_enabled || !tf.voiced) && midi_tonal_active_) {
            midi_ring_.push(MidiEvent{MidiEventType::NoteOff, tonal_ch, midi_tonal_note_, 0});
            midi_tonal_active_ = false;
        } else if (tonal_midi_enabled && tf.voiced) {
            const float f_midi = 69.0f + 12.0f * std::log2(std::max(tf.f0_hz, 20.0f) / 440.0f);
            if (!midi_tonal_active_) {
                const uint8_t note = static_cast<uint8_t>(std::clamp(std::lround(f_midi), 0L, 127L));
                const uint8_t vel = static_cast<uint8_t>(std::clamp(std::lround(tf.env * 255.0f), 1L, 127L));
                midi_ring_.push(MidiEvent{MidiEventType::NoteOn, tonal_ch, note, vel});
                midi_tonal_note_ = note;
                midi_tonal_active_ = true;
                midi_cc_decim_ = 0;
            } else if (std::abs(f_midi - static_cast<float>(midi_tonal_note_)) > retrigger_st) {
                const uint8_t new_note = static_cast<uint8_t>(std::clamp(std::lround(f_midi), 0L, 127L));
                const uint8_t vel = static_cast<uint8_t>(std::clamp(std::lround(tf.env * 255.0f), 1L, 127L));
                midi_ring_.push(MidiEvent{MidiEventType::NoteOff, tonal_ch, midi_tonal_note_, 0});
                midi_ring_.push(MidiEvent{MidiEventType::NoteOn, tonal_ch, new_note, vel});
                midi_tonal_note_ = new_note;
                midi_cc_decim_ = 0;
            } else if (++midi_cc_decim_ >= 4) {
                midi_cc_decim_ = 0;
                const float bend_semi = std::clamp(f_midi - static_cast<float>(midi_tonal_note_), -2.0f, 2.0f);
                const int bend_14 = std::clamp(static_cast<int>(std::lround(8192.0f + bend_semi * 4096.0f)), 0, 16383);
                midi_ring_.push(MidiEvent{
                    MidiEventType::PitchBend,
                    tonal_ch,
                    static_cast<uint8_t>(bend_14 & 0x7Fu),
                    static_cast<uint8_t>((bend_14 >> 7) & 0x7Fu)});
                const uint8_t expr = static_cast<uint8_t>(std::clamp(std::lround(tf.env * 254.0f), 0L, 127L));
                midi_ring_.push(MidiEvent{MidiEventType::ControlChange, tonal_ch, 11, expr});
                const uint8_t breath = static_cast<uint8_t>(std::clamp(std::lround(tf.noisiness * 127.0f), 0L, 127L));
                midi_ring_.push(MidiEvent{MidiEventType::ControlChange, tonal_ch, 2, breath});
            }
        }
    }

    if (has_primary_) {
        const size_t pushed_primary = primary_.ring.push_batch(stereo_sample_scratch_.data(), frames);
        if (pushed_primary < frames) {
            primary_.overruns.fetch_add(frames - pushed_primary, std::memory_order_relaxed);
        }
    }

    if (has_aux_) {
        if (aux_stems_) {
            const size_t pushed_aux = aux_.stem_ring.push_batch(stem_sample_scratch_.data(), frames);
            if (pushed_aux < frames) {
                aux_.overruns.fetch_add(frames - pushed_aux, std::memory_order_relaxed);
            }
        } else {
            const size_t pushed_aux = aux_.ring.push_batch(stereo_sample_scratch_.data(), frames);
            if (pushed_aux < frames) {
                aux_.overruns.fetch_add(frames - pushed_aux, std::memory_order_relaxed);
            }
        }
    }

    if (enable_record_ring_) {
        record_ring_.push_batch(stereo_sample_scratch_.data(), frames);
    }

    const SafetyMetrics& sm = dsp_engine_.safety_metrics();
    rt_output_non_finite_ += block_non_finite;
    update_atomic_max(peak_abs_, std::max(block_peak, sm.peak_abs));
    in_rms_.store(std::sqrt(in_sum_sq / static_cast<float>(frames)), std::memory_order_relaxed);
    in_raw_peak_abs_.store(in_raw_peak, std::memory_order_relaxed);
    in_clean_rms_.store(std::sqrt(in_clean_sum_sq / static_cast<float>(frames)), std::memory_order_relaxed);
    in_clean_peak_abs_.store(in_clean_peak, std::memory_order_relaxed);
    gate_gain_.store(dsp_engine_.last_gate_gain(), std::memory_order_relaxed);
    gr_db_.store(block_gr_db, std::memory_order_relaxed);
    out_rms_.store(std::sqrt(out_sum_sq / static_cast<float>(frames)), std::memory_order_relaxed);
    out_peak_abs_.store(block_peak, std::memory_order_relaxed);
    const uint64_t end_ticks = mach_absolute_time();
    last_in_cb_ns_.store(static_cast<uint64_t>(static_cast<double>(end_ticks) * mach_ns_per_tick_), std::memory_order_relaxed);
    non_finite_count_.store(sm.non_finite_count + rt_output_non_finite_, std::memory_order_relaxed);
    clipped_count_.store(sm.clipped_count, std::memory_order_relaxed);
    if (block_kicks) kick_count_.fetch_add(block_kicks, std::memory_order_relaxed);
    if (block_snares) snare_count_.fetch_add(block_snares, std::memory_order_relaxed);
    if (block_hats) hat_count_.fetch_add(block_hats, std::memory_order_relaxed);
    last_f0_hz_.store(tf.f0_hz, std::memory_order_relaxed);
    last_f1_hz_.store(tf.f1_hz, std::memory_order_relaxed);
    last_f2_hz_.store(tf.f2_hz, std::memory_order_relaxed);
    last_voiced_.store(tf.voiced, std::memory_order_relaxed);

    const uint64_t elapsed_ns = static_cast<uint64_t>(
        static_cast<double>(mach_absolute_time() - t0) * mach_ns_per_tick_);
    update_atomic_max(max_callback_ns_, elapsed_ns);
    total_callback_ns_.fetch_add(elapsed_ns, std::memory_order_relaxed);
    input_callbacks_.fetch_add(1, std::memory_order_relaxed);

    return noErr;
}

OSStatus AuhalEngine::handle_output(OutputStream& stream,
                                    AudioUnitRenderActionFlags* io_action_flags,
                                    UInt32 in_number_frames,
                                    AudioBufferList* io_data) noexcept {
    disable_denormals_rt();
    if (io_data == nullptr || in_number_frames == 0) {
        return noErr;
    }

    const size_t total_frames = static_cast<size_t>(in_number_frames);
    size_t offset = 0;
    while (offset < total_frames) {
        const size_t chunk = std::min(total_frames - offset, kMaxBlockFrames);

        if (stream.stems_mode) {
            stream.resampler.pull_stems(stream.stem_ring, stream.stem_scratch.data(), chunk, stream.rt_underruns);
            const uint32_t s0 = stream.start_ch_0based;
            const uint32_t span = (stream.stem_layout == StemLayout::Compact4)
                                      ? 4u
                                      : ((stream.stem_layout == StemLayout::Mono6 ||
                                          stream.stem_layout == StemLayout::Stereo6_3to8)
                                             ? 6u
                                             : ((stream.stem_layout == StemLayout::Stereo8) ? 8u : 12u));
            auto pack_vals = [&](const StemOutputs& st, float vals[12]) noexcept {
                if (stream.stem_layout == StemLayout::Compact4) {
                    vals[0] = 0.5f * (st.kick.l + st.kick.r);
                    vals[1] = 0.5f * (st.snare.l + st.snare.r);
                    vals[2] = 0.5f * (st.hat.l + st.hat.r);
                    vals[3] = 0.5f * (st.tonal.l + st.tonal.r);
                } else if (stream.stem_layout == StemLayout::Stereo6_3to8) {
                    vals[0] = st.kick.l;  vals[1] = st.kick.r;
                    vals[2] = std::clamp(st.snare.l + st.hat.l, -1.0f, 1.0f);
                    vals[3] = std::clamp(st.snare.r + st.hat.r, -1.0f, 1.0f);
                    vals[4] = st.tonal.l; vals[5] = st.tonal.r;
                } else if (stream.stem_layout == StemLayout::Stereo8) {
                    vals[0] = st.kick.l;  vals[1] = st.kick.r;
                    vals[2] = st.snare.l; vals[3] = st.snare.r;
                    vals[4] = st.hat.l;   vals[5] = st.hat.r;
                    vals[6] = st.tonal.l; vals[7] = st.tonal.r;
                } else if (stream.stem_layout == StemLayout::Mono6) {
                    vals[0] = 0.5f * (st.mix.l + st.mix.r);
                    vals[1] = 0.5f * (st.kick.l + st.kick.r);
                    vals[2] = 0.5f * (st.snare.l + st.snare.r);
                    vals[3] = 0.5f * (st.hat.l + st.hat.r);
                    vals[4] = 0.5f * (st.tonal.l + st.tonal.r);
                    vals[5] = 0.5f * (st.dry.l + st.dry.r);
                } else {
                    vals[0] = st.mix.l; vals[1] = st.mix.r;
                    vals[2] = st.kick.l; vals[3] = st.kick.r;
                    vals[4] = st.snare.l; vals[5] = st.snare.r;
                    vals[6] = st.hat.l; vals[7] = st.hat.r;
                    vals[8] = st.tonal.l; vals[9] = st.tonal.r;
                    vals[10] = st.dry.l; vals[11] = st.dry.r;
                }
            };
            if (io_data->mNumberBuffers == 1) {
                auto* buf = static_cast<float*>(io_data->mBuffers[0].mData);
                if (buf != nullptr) {
                    const uint32_t ch = io_data->mBuffers[0].mNumberChannels;
                    for (size_t i = 0; i < chunk; ++i) {
                        float vals[12]{};
                        pack_vals(stream.stem_scratch[i], vals);
                        const size_t base = (offset + i) * ch;
                        for (uint32_t c = 0; c < ch; ++c) {
                            const bool in_range = (c >= s0 && c < s0 + span);
                            buf[base + c] = in_range ? vals[c - s0] : 0.0f;
                        }
                    }
                }
            } else {
                for (UInt32 c = 0; c < io_data->mNumberBuffers; ++c) {
                    auto* dst = static_cast<float*>(io_data->mBuffers[c].mData);
                    if (dst != nullptr && (c < s0 || c >= s0 + span)) {
                        std::fill_n(dst + offset, chunk, 0.0f);
                    }
                }
                for (size_t i = 0; i < chunk; ++i) {
                    float vals[12]{};
                    pack_vals(stream.stem_scratch[i], vals);
                    for (uint32_t rel = 0; rel < span; ++rel) {
                        const UInt32 c = s0 + rel;
                        if (c < io_data->mNumberBuffers) {
                            auto* dst = static_cast<float*>(io_data->mBuffers[c].mData);
                            if (dst != nullptr) dst[offset + i] = vals[rel];
                        }
                    }
                }
            }
        } else {
            stream.resampler.pull_stereo(stream.ring, stream.scratch.data(), chunk, stream.rt_underruns);

            if (stream.chime_pos < stream.chime_len && stream.actual_sr > 0.0) {
                const float inv_len = 1.0f / static_cast<float>(stream.chime_len);
                const float w = kTwoPi * 523.25f / static_cast<float>(stream.actual_sr);
                for (size_t i = 0; i < chunk && stream.chime_pos < stream.chime_len; ++i, ++stream.chime_pos) {
                    const float p = static_cast<float>(stream.chime_pos);
                    const float env = 0.16f * std::sin(kPi * p * inv_len);
                    const float c = env * std::sin(w * p);
                    stream.scratch[i].l = std::clamp(stream.scratch[i].l + c, -1.0f, 1.0f);
                    stream.scratch[i].r = std::clamp(stream.scratch[i].r + c, -1.0f, 1.0f);
                }
            }

            const uint32_t s0 = stream.start_ch_0based;
            if (io_data->mNumberBuffers == 1) {
                auto* buf = static_cast<float*>(io_data->mBuffers[0].mData);
                if (buf != nullptr) {
                    const uint32_t ch = io_data->mBuffers[0].mNumberChannels;
                    if (ch <= 1) {
                        for (size_t i = 0; i < chunk; ++i) {
                            buf[offset + i] = 0.5f * (stream.scratch[i].l + stream.scratch[i].r);
                        }
                    } else {
                        for (size_t i = 0; i < chunk; ++i) {
                            const size_t base = (offset + i) * ch;
                            for (uint32_t c = 0; c < ch; ++c) {
                                if (c == s0) buf[base + c] = stream.scratch[i].l;
                                else if (c == s0 + 1) buf[base + c] = stream.scratch[i].r;
                                else buf[base + c] = 0.0f;
                            }
                        }
                    }
                }
            } else {
                for (UInt32 c = 0; c < io_data->mNumberBuffers; ++c) {
                    auto* dst = static_cast<float*>(io_data->mBuffers[c].mData);
                    if (dst != nullptr && c != s0 && c != s0 + 1) {
                        std::fill_n(dst + offset, chunk, 0.0f);
                    }
                }
                if (s0 < io_data->mNumberBuffers) {
                    auto* ch0 = static_cast<float*>(io_data->mBuffers[s0].mData);
                    if (ch0 != nullptr) {
                        for (size_t i = 0; i < chunk; ++i) ch0[offset + i] = stream.scratch[i].l;
                    }
                }
                if (s0 + 1 < io_data->mNumberBuffers) {
                    auto* ch1 = static_cast<float*>(io_data->mBuffers[s0 + 1].mData);
                    if (ch1 != nullptr) {
                        for (size_t i = 0; i < chunk; ++i) ch1[offset + i] = stream.scratch[i].r;
                    }
                }
            }
        }
        offset += chunk;
    }

    if (!stream.resampler.is_started() && stream.chime_pos >= stream.chime_len && io_action_flags != nullptr) {
        *io_action_flags |= kAudioUnitRenderAction_OutputIsSilence;
    }

    stream.underruns.store(stream.rt_underruns, std::memory_order_relaxed);
    stream.callbacks.fetch_add(1, std::memory_order_relaxed);
    return noErr;
}

}  // namespace vt
