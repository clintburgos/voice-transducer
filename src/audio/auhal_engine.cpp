// Drives low-latency CoreAudio input and dual output AudioUnits over SPSC rings with filtered-PI drift resampling and xrun/callback timing telemetry.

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

bool AuhalEngine::start(const AuhalConfig& cfg, std::string& err_msg) {
    stop();
    cfg_ = cfg;

    if (cfg_.input_device.id == 0 || cfg_.input_device.input_channels == 0) {
        err_msg = "Invalid input device (no input channels)";
        return false;
    }
    if (cfg_.output_device.id == 0 || cfg_.output_device.output_channels == 0) {
        err_msg = "Invalid primary output device (no output channels)";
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

    try_set_device_sample_rate(cfg_.input_device, cfg_.sample_rate);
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
        err_msg = "Failed to initialize input AUHAL";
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

    engine_sr_ = (std::abs(actual_in_sr_ - cfg_.sample_rate) > 0.5) ? actual_in_sr_ : cfg_.sample_rate;

    // 2. Configure Primary & Optional Auxiliary Output AUHALs
    auto setup_output_unit = [&](OutputStream& out,
                                 const AudioDeviceInfo& dev,
                                 AURenderCallback cb_proc,
                                 const char* label) -> bool {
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
            try_set_device_sample_rate(dev, cfg_.sample_rate);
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
        out.resampler.configure(engine_sr_, out.actual_sr, out.target_prefill);
        out.scratch.assign(kMaxBlockFrames, StereoSample{});
        out.callbacks.store(0, std::memory_order_relaxed);
        out.rt_underruns = 0;
        out.underruns.store(0, std::memory_order_relaxed);
        out.overruns.store(0, std::memory_order_relaxed);
        return true;
    };

    if (!setup_output_unit(primary_, cfg_.output_device, &AuhalEngine::primary_render_callback, "primary output")) {
        cleanup_units();
        return false;
    }

    has_aux_ = cfg_.aux_output_device.has_value();
    if (has_aux_) {
        if (!setup_output_unit(aux_, *cfg_.aux_output_device, &AuhalEngine::aux_render_callback, "auxiliary output")) {
            cleanup_units();
            return false;
        }
    }

    // 3. Configure DSP engine and pre-allocate all RT scratch buffers before AudioOutputUnitStart
    EngineConfig dsp_cfg;
    dsp_cfg.sample_rate = static_cast<float>(engine_sr_);
    dsp_cfg.dry_mix = cfg_.dry_mix;
    dsp_engine_.configure(dsp_cfg);

    mono_scratch_.assign(kMaxBlockFrames, 0.0f);
    stereo_float_scratch_.assign(kMaxBlockFrames * 2, 0.0f);
    stereo_sample_scratch_.assign(kMaxBlockFrames, StereoSample{});
    auhal_in_storage_.assign(static_cast<size_t>(in_channels_) * kMaxBlockFrames, 0.0f);
    const size_t abl_bytes = offsetof(AudioBufferList, mBuffers) + static_cast<size_t>(in_channels_) * sizeof(AudioBuffer);
    auhal_in_abl_bytes_.assign(abl_bytes, 0);

    input_callbacks_.store(0, std::memory_order_relaxed);
    max_callback_ns_.store(0, std::memory_order_relaxed);
    total_callback_ns_.store(0, std::memory_order_relaxed);
    peak_abs_.store(0.0f, std::memory_order_relaxed);
    rt_output_non_finite_ = 0;
    non_finite_count_.store(0, std::memory_order_relaxed);

    running_.store(true, std::memory_order_release);

    if (AudioOutputUnitStart(primary_.unit) != noErr) {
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
}

AuhalStats AuhalEngine::snapshot_stats() const noexcept {
    AuhalStats s;
    s.engine_sr = engine_sr_;
    s.actual_in_sr = actual_in_sr_;
    s.actual_out_sr = primary_.actual_sr;
    s.actual_aux_sr = has_aux_ ? aux_.actual_sr : 0.0;
    s.actual_in_frames = actual_in_frames_;
    s.actual_out_frames = primary_.actual_frames;
    s.actual_aux_frames = has_aux_ ? aux_.actual_frames : 0;
    s.target_prefill_primary = primary_.target_prefill;
    s.target_prefill_aux = has_aux_ ? aux_.target_prefill : 0;
    s.input_callbacks = input_callbacks_.load(std::memory_order_relaxed);
    s.output_callbacks = primary_.callbacks.load(std::memory_order_relaxed);
    s.aux_callbacks = has_aux_ ? aux_.callbacks.load(std::memory_order_relaxed) : 0;
    s.primary_underruns = primary_.underruns.load(std::memory_order_relaxed);
    s.primary_overruns = primary_.overruns.load(std::memory_order_relaxed);
    s.aux_underruns = has_aux_ ? aux_.underruns.load(std::memory_order_relaxed) : 0;
    s.aux_overruns = has_aux_ ? aux_.overruns.load(std::memory_order_relaxed) : 0;
    const uint64_t max_ns = max_callback_ns_.load(std::memory_order_relaxed);
    const uint64_t total_ns = total_callback_ns_.load(std::memory_order_relaxed);
    s.max_callback_ms = static_cast<double>(max_ns) * 1e-6;
    s.avg_callback_ms = (s.input_callbacks > 0)
                            ? (static_cast<double>(total_ns) / static_cast<double>(s.input_callbacks)) * 1e-6
                            : 0.0;
    s.peak_abs = peak_abs_.load(std::memory_order_relaxed);
    s.non_finite_count = non_finite_count_.load(std::memory_order_relaxed);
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
    fesetenv(FE_DFL_DISABLE_DENORMS_ENV);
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
        return err;
    }

    const size_t frames = static_cast<size_t>(in_number_frames);
    const float inv_ch = 1.0f / static_cast<float>(in_channels_);
    for (size_t i = 0; i < frames; ++i) {
        float sum = 0.0f;
        for (uint32_t c = 0; c < in_channels_; ++c) {
            const auto* ch_ptr = static_cast<const float*>(abl->mBuffers[c].mData);
            const float v = ch_ptr[i];
            sum += std::isfinite(v) ? v : 0.0f;
        }
        mono_scratch_[i] = sum * inv_ch;
    }

    dsp_engine_.process_block(mono_scratch_.data(), stereo_float_scratch_.data(), frames);

    float block_peak = 0.0f;
    uint64_t block_non_finite = 0;
    for (size_t i = 0; i < frames; ++i) {
        float l = stereo_float_scratch_[2 * i];
        float r = stereo_float_scratch_[2 * i + 1];
        if (!std::isfinite(l)) {
            ++block_non_finite;
            l = 0.0f;
        }
        if (!std::isfinite(r)) {
            ++block_non_finite;
            r = 0.0f;
        }
        block_peak = std::max(block_peak, std::max(std::abs(l), std::abs(r)));
        stereo_sample_scratch_[i] = StereoSample{l, r};
    }

    const size_t pushed_primary = primary_.ring.push_batch(stereo_sample_scratch_.data(), frames);
    if (pushed_primary < frames) {
        primary_.overruns.fetch_add(frames - pushed_primary, std::memory_order_relaxed);
    }

    if (has_aux_) {
        const size_t pushed_aux = aux_.ring.push_batch(stereo_sample_scratch_.data(), frames);
        if (pushed_aux < frames) {
            aux_.overruns.fetch_add(frames - pushed_aux, std::memory_order_relaxed);
        }
    }

    const SafetyMetrics& sm = dsp_engine_.safety_metrics();
    rt_output_non_finite_ += block_non_finite;
    update_atomic_max(peak_abs_, std::max(block_peak, sm.peak_abs));
    non_finite_count_.store(sm.non_finite_count + rt_output_non_finite_, std::memory_order_relaxed);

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
    fesetenv(FE_DFL_DISABLE_DENORMS_ENV);
    if (io_data == nullptr || in_number_frames == 0) {
        return noErr;
    }

    const size_t total_frames = static_cast<size_t>(in_number_frames);
    size_t offset = 0;
    while (offset < total_frames) {
        const size_t chunk = std::min(total_frames - offset, kMaxBlockFrames);
        stream.resampler.pull_stereo(stream.ring, stream.scratch.data(), chunk, stream.rt_underruns);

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
                        buf[base] = stream.scratch[i].l;
                        buf[base + 1] = stream.scratch[i].r;
                        for (uint32_t c = 2; c < ch; ++c) {
                            buf[base + c] = 0.0f;
                        }
                    }
                }
            }
        } else {
            auto* ch0 = static_cast<float*>(io_data->mBuffers[0].mData);
            auto* ch1 = static_cast<float*>(io_data->mBuffers[1].mData);
            if (ch0 != nullptr && ch1 != nullptr) {
                for (size_t i = 0; i < chunk; ++i) {
                    ch0[offset + i] = stream.scratch[i].l;
                    ch1[offset + i] = stream.scratch[i].r;
                }
            }
            for (UInt32 c = 2; c < io_data->mNumberBuffers; ++c) {
                auto* extra = static_cast<float*>(io_data->mBuffers[c].mData);
                if (extra != nullptr) {
                    std::fill_n(extra + offset, chunk, 0.0f);
                }
            }
        }
        offset += chunk;
    }

    if (!stream.resampler.is_started() && io_action_flags != nullptr) {
        *io_action_flags |= kAudioUnitRenderAction_OutputIsSilence;
    }

    stream.underruns.store(stream.rt_underruns, std::memory_order_relaxed);
    stream.callbacks.fetch_add(1, std::memory_order_relaxed);
    return noErr;
}

}  // namespace vt
