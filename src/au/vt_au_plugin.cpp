// Implements a zero-dependency macOS AudioUnit v2 effect plugin (aufx/VTrd/ClBu) wrapping libdsp TransducerEngine.

#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"
#include "dsp/types.hpp"

#include <AudioToolbox/AudioComponent.h>
#include <AudioUnit/AudioUnit.h>
#include <AudioUnit/AudioUnitProperties.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace {

enum ParamId : AudioUnitParameterID {
    kParamPreset = 0,
    kParamVoice = 1,
    kParamInputGainDb = 2,
    kParamDryMix = 3,
    kParamPercLevel = 4,
    kParamTonalLevel = 5,
    kParamSubLevel = 6,
    kParamPercThresh = 7,
    kParamTonalThreshDb = 8,
    kParamFormantShiftSt = 9,
    kParamResonatorQ = 10,
    kParamBreathBypass = 11,
    kParamAllowOverlap = 12,
    kParamPercMute = 13,
    kParamTonalMute = 14,
    kParamBypass = 15,
    kParamOutputTrimDb = 16,
    kParamGateDb = 17,
    kParamHpfHz = 18,
    kParamDroneHz = 19,
    kParamDroneLevel = 20,
    kParamKickHz = 21,
    kParamKickDecayMs = 22,
    kParamSnareHz = 23,
    kParamSnareDecayMs = 24,
    kParamHatDecayMs = 25,
    kParamMinF0 = 26,
    kParamMaxF0 = 27,
    kParamVoicingDPrime = 28,
    kParamBreathGain = 29,
    kParamCount = 30
};

struct ParamSpec {
    AudioUnitParameterID id;
    const char* name;
    AudioUnitParameterUnit unit;
    Float32 min_val;
    Float32 max_val;
    Float32 def_val;
};

constexpr ParamSpec kParamSpecs[kParamCount] = {
    {kParamPreset,         "Preset",           kAudioUnitParameterUnit_Indexed,           0.0f,  14.0f,   0.0f},
    {kParamVoice,          "Voice",            kAudioUnitParameterUnit_Indexed,           0.0f,   4.0f,   0.0f},
    {kParamInputGainDb,    "Input Gain",       kAudioUnitParameterUnit_Decibels,        -24.0f,  36.0f,   0.0f},
    {kParamDryMix,         "Dry Mix",          kAudioUnitParameterUnit_Generic,           0.0f,   1.0f,   0.0f},
    {kParamPercLevel,      "Perc Level",       kAudioUnitParameterUnit_LinearGain,        0.0f,   2.0f,   1.0f},
    {kParamTonalLevel,     "Tonal Level",      kAudioUnitParameterUnit_LinearGain,        0.0f,   2.0f,   1.0f},
    {kParamSubLevel,       "Sub Level",        kAudioUnitParameterUnit_LinearGain,        0.0f,   2.0f,   0.25f},
    {kParamPercThresh,     "Perc Thresh",      kAudioUnitParameterUnit_Generic,           0.1f,   4.0f,   1.0f},
    {kParamTonalThreshDb,  "Tonal Threshold",  kAudioUnitParameterUnit_Decibels,        -80.0f, -10.0f, -50.0f},
    {kParamFormantShiftSt, "Formant Shift",    kAudioUnitParameterUnit_RelativeSemiTones, -12.0f, 12.0f,  0.0f},
    {kParamResonatorQ,     "Resonator Q",      kAudioUnitParameterUnit_Generic,           0.25f,  4.0f,   1.0f},
    {kParamBreathBypass,   "Breath Bypass",    kAudioUnitParameterUnit_Boolean,           0.0f,   1.0f,   0.0f},
    {kParamAllowOverlap,   "Allow Overlap",    kAudioUnitParameterUnit_Boolean,           0.0f,   1.0f,   0.0f},
    {kParamPercMute,       "Perc Mute",        kAudioUnitParameterUnit_Boolean,           0.0f,   1.0f,   0.0f},
    {kParamTonalMute,      "Tonal Mute",       kAudioUnitParameterUnit_Boolean,           0.0f,   1.0f,   0.0f},
    {kParamBypass,         "Bypass",           kAudioUnitParameterUnit_Boolean,           0.0f,   1.0f,   0.0f},
    {kParamOutputTrimDb,   "Output Trim",      kAudioUnitParameterUnit_Decibels,        -24.0f,  24.0f,   0.0f},
    {kParamGateDb,         "Noise Gate",       kAudioUnitParameterUnit_Decibels,        -90.0f,  -6.0f, -90.0f},
    {kParamHpfHz,          "Rumble HPF",       kAudioUnitParameterUnit_Hertz,             5.0f, 300.0f,   5.0f},
    {kParamDroneHz,        "Drone Hz",         kAudioUnitParameterUnit_Hertz,            30.0f, 1000.0f, 130.81f},
    {kParamDroneLevel,     "Drone Level",      kAudioUnitParameterUnit_LinearGain,        0.0f,   1.0f,   0.0f},
    {kParamKickHz,         "Kick Hz",          kAudioUnitParameterUnit_Hertz,            25.0f, 120.0f,  48.0f},
    {kParamKickDecayMs,    "Kick Decay",       kAudioUnitParameterUnit_Milliseconds,     30.0f, 600.0f, 140.0f},
    {kParamSnareHz,        "Snare Hz",         kAudioUnitParameterUnit_Hertz,           100.0f, 400.0f, 185.0f},
    {kParamSnareDecayMs,   "Snare Decay",      kAudioUnitParameterUnit_Milliseconds,     20.0f, 400.0f,  75.0f},
    {kParamHatDecayMs,     "Hat Decay",        kAudioUnitParameterUnit_Milliseconds,     10.0f, 200.0f,  38.0f},
    {kParamMinF0,          "Min F0",           kAudioUnitParameterUnit_Hertz,            30.0f, 200.0f,  75.0f},
    {kParamMaxF0,          "Max F0",           kAudioUnitParameterUnit_Hertz,           200.0f, 2000.0f, 800.0f},
    {kParamVoicingDPrime,  "Voicing D'",       kAudioUnitParameterUnit_Generic,           0.20f,  0.65f,  0.30f},
    {kParamBreathGain,     "Breath Gain",      kAudioUnitParameterUnit_LinearGain,        0.0f,   2.0f,   1.0f},
};

constexpr const char* kVoiceLabels[5] = {"Saw Formant", "Sub Bass", "Warm Keys", "Harmonic", "Drone Only"};

AudioStreamBasicDescription make_default_asbd(Float64 sr, UInt32 ch) {
    AudioStreamBasicDescription asbd{};
    asbd.mSampleRate = sr;
    asbd.mFormatID = kAudioFormatLinearPCM;
    asbd.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
    asbd.mBytesPerPacket = sizeof(Float32);
    asbd.mFramesPerPacket = 1;
    asbd.mBytesPerFrame = sizeof(Float32);
    asbd.mChannelsPerFrame = ch;
    asbd.mBitsPerChannel = 32;
    return asbd;
}

struct PropListener {
    AudioUnitPropertyID id = 0;
    AudioUnitPropertyListenerProc proc = nullptr;
    void* user = nullptr;
};

struct VtAudioUnit {
    AudioComponentPlugInInterface iface{};
    AudioComponentInstance instance = nullptr;
    vt::TransducerEngine engine{};
    vt::EngineConfig cfg{};

    AudioStreamBasicDescription in_fmt = make_default_asbd(48000.0, 2);
    AudioStreamBasicDescription out_fmt = make_default_asbd(48000.0, 2);
    AURenderCallbackStruct input_cb{};
    AudioUnitConnection input_conn{};
    bool use_conn = false;
    UInt32 max_frames = 4096;
    UInt32 initialized = 0;
    Float32 params[kParamCount]{};
    Float32 last_preset = 0.0f;
    SInt32 current_preset_num = 0;
    std::string custom_preset_name;

    std::vector<PropListener> listeners;
    std::vector<float> in_scratch[2];
    std::vector<float> out_scratch[2];
    std::vector<uint8_t> abl_storage;

    VtAudioUnit() {
        for (UInt32 i = 0; i < kParamCount; ++i) {
            params[i] = kParamSpecs[i].def_val;
        }
        in_scratch[0].assign(4096, 0.0f);
        in_scratch[1].assign(4096, 0.0f);
        out_scratch[0].assign(4096, 0.0f);
        out_scratch[1].assign(4096, 0.0f);
        abl_storage.assign(offsetof(AudioBufferList, mBuffers) + 2 * sizeof(AudioBuffer), 0);
        cfg.sample_rate = 48000.0f;
        custom_preset_name = "default";
        engine.configure(cfg);
    }

    void notify(AudioUnitPropertyID id, AudioUnitScope scope, AudioUnitElement elem) {
        for (const auto& l : listeners) {
            if (l.id == id && l.proc != nullptr) {
                l.proc(l.user, instance, id, scope, elem);
            }
        }
    }

    void apply_preset_forced(Float32 val) noexcept {
        const auto& infos = vt::list_preset_infos();
        const size_t idx = std::min(infos.size() - 1, static_cast<size_t>(std::max(0L, std::lround(val))));
        last_preset = static_cast<Float32>(idx);
        current_preset_num = static_cast<SInt32>(idx);
        params[kParamPreset] = last_preset;
        custom_preset_name = infos[idx].name;
        vt::apply_preset(infos[idx].name, cfg);
        engine.set_dry_mix(cfg.dry_mix);
        engine.set_tonal_only(cfg.tonal_only);
        engine.set_perc_only(cfg.perc_only);
        engine.set_allow_overlap(cfg.allow_overlap);
        engine.set_voice(cfg.voice);
        engine.set_formant_shift(cfg.formant_shift);
        engine.set_resonator_q_scale(cfg.resonator_q_scale);
        engine.set_breath_gain(cfg.breath_gain);
        engine.set_breath_bypass(cfg.breath_bypass);
        engine.set_sub_level(cfg.sub_level);
        engine.set_drone(cfg.drone_hz, cfg.drone_level);
        engine.set_perc_thresh(cfg.perc_thresh_scale, cfg.kick_thresh_scale, cfg.snare_thresh_scale, cfg.hat_thresh_scale);
        engine.set_perc_cooldown_ms(cfg.perc_cooldown_ms);
        engine.set_drum_tuning(cfg.kick_freq_hz, cfg.kick_decay_ms, cfg.snare_freq_hz, cfg.snare_decay_ms, cfg.hat_decay_ms);
        engine.set_tonal_thresholds_db(cfg.tonal_enter_db, cfg.tonal_exit_db);
        engine.set_voicing_d_prime_exit(cfg.voicing_d_prime_exit);
        engine.set_f0_range(cfg.min_f0_hz, cfg.max_f0_hz);
        params[kParamVoice] = static_cast<float>(cfg.voice);
        params[kParamDryMix] = cfg.dry_mix;
        params[kParamSubLevel] = cfg.sub_level;
        params[kParamPercThresh] = cfg.perc_thresh_scale;
        params[kParamTonalThreshDb] = cfg.tonal_enter_db;
        params[kParamFormantShiftSt] = 12.0f * std::log2(std::max(0.5f, cfg.formant_shift));
        params[kParamResonatorQ] = cfg.resonator_q_scale;
        params[kParamBreathBypass] = cfg.breath_bypass ? 1.0f : 0.0f;
        params[kParamAllowOverlap] = cfg.allow_overlap ? 1.0f : 0.0f;
        params[kParamDroneHz] = cfg.drone_hz > 0.0f ? cfg.drone_hz : 130.81f;
        params[kParamDroneLevel] = cfg.drone_level;
        params[kParamKickHz] = cfg.kick_freq_hz;
        params[kParamKickDecayMs] = cfg.kick_decay_ms;
        params[kParamSnareHz] = cfg.snare_freq_hz;
        params[kParamSnareDecayMs] = cfg.snare_decay_ms;
        params[kParamHatDecayMs] = cfg.hat_decay_ms;
        params[kParamMinF0] = cfg.min_f0_hz;
        params[kParamMaxF0] = cfg.max_f0_hz;
        params[kParamVoicingDPrime] = cfg.voicing_d_prime_exit;
        params[kParamBreathGain] = cfg.breath_gain;
    }

    void apply_param(AudioUnitParameterID id, AudioUnitParameterValue v) noexcept {
        if (id >= kParamCount) return;
        const auto& spec = kParamSpecs[id];
        const float val = std::isfinite(v) ? vt::clampf(v, spec.min_val, spec.max_val) : spec.def_val;
        params[id] = val;

        switch (id) {
            case kParamPreset: {
                if (std::abs(val - last_preset) > 0.4f) {
                    apply_preset_forced(val);
                }
                break;
            }
            case kParamVoice:          engine.set_voice(static_cast<vt::SynthVoice>(std::lround(val))); break;
            case kParamInputGainDb:    engine.set_input_gain(vt::db_to_lin(val)); break;
            case kParamDryMix:         engine.set_dry_mix(val); break;
            case kParamPercLevel:      engine.set_perc_level(val); break;
            case kParamTonalLevel:     engine.set_tonal_level(val); break;
            case kParamSubLevel:       engine.set_sub_level(val); break;
            case kParamPercThresh:     engine.set_perc_thresh(val, cfg.kick_thresh_scale, cfg.snare_thresh_scale, cfg.hat_thresh_scale); break;
            case kParamTonalThreshDb:  engine.set_tonal_thresholds_db(val, val - 4.0f); break;
            case kParamFormantShiftSt: engine.set_formant_shift(std::pow(2.0f, val / 12.0f)); break;
            case kParamResonatorQ:     engine.set_resonator_q_scale(val); break;
            case kParamBreathBypass:   engine.set_breath_bypass(val >= 0.5f); break;
            case kParamAllowOverlap:   engine.set_allow_overlap(val >= 0.5f); break;
            case kParamPercMute:       engine.set_perc_mute(val >= 0.5f); break;
            case kParamTonalMute:      engine.set_tonal_mute(val >= 0.5f); break;
            case kParamBypass:         engine.set_bypass(val >= 0.5f); break;
            case kParamOutputTrimDb:   engine.set_output_trim(vt::db_to_lin(val)); break;
            case kParamGateDb:         cfg.noise_gate_db = val; engine.set_noise_gate_db(val); break;
            case kParamHpfHz:          cfg.wind_hpf_hz = val; engine.set_wind_hpf_hz(val); break;
            case kParamDroneHz:        cfg.drone_hz = val; engine.set_drone(val, params[kParamDroneLevel]); break;
            case kParamDroneLevel:     cfg.drone_level = val; engine.set_drone(params[kParamDroneHz], val); break;
            case kParamKickHz:         cfg.kick_freq_hz = val; engine.set_drum_tuning(val, params[kParamKickDecayMs], params[kParamSnareHz], params[kParamSnareDecayMs], params[kParamHatDecayMs]); break;
            case kParamKickDecayMs:    cfg.kick_decay_ms = val; engine.set_drum_tuning(params[kParamKickHz], val, params[kParamSnareHz], params[kParamSnareDecayMs], params[kParamHatDecayMs]); break;
            case kParamSnareHz:        cfg.snare_freq_hz = val; engine.set_drum_tuning(params[kParamKickHz], params[kParamKickDecayMs], val, params[kParamSnareDecayMs], params[kParamHatDecayMs]); break;
            case kParamSnareDecayMs:   cfg.snare_decay_ms = val; engine.set_drum_tuning(params[kParamKickHz], params[kParamKickDecayMs], params[kParamSnareHz], val, params[kParamHatDecayMs]); break;
            case kParamHatDecayMs:     cfg.hat_decay_ms = val; engine.set_drum_tuning(params[kParamKickHz], params[kParamKickDecayMs], params[kParamSnareHz], params[kParamSnareDecayMs], val); break;
            case kParamMinF0:          cfg.min_f0_hz = val; engine.set_f0_range(val, params[kParamMaxF0]); break;
            case kParamMaxF0:          cfg.max_f0_hz = val; engine.set_f0_range(params[kParamMinF0], val); break;
            case kParamVoicingDPrime:  cfg.voicing_d_prime_exit = val; engine.set_voicing_d_prime_exit(val); break;
            case kParamBreathGain:     cfg.breath_gain = val; engine.set_breath_gain(val); break;
            default: break;
        }
    }
};

OSStatus vt_open(void* self, AudioComponentInstance comp_inst) {
    auto* au = static_cast<VtAudioUnit*>(self);
    au->instance = comp_inst;
    return noErr;
}

OSStatus vt_close(void* self) {
    delete static_cast<VtAudioUnit*>(self);
    return noErr;
}

OSStatus vt_initialize(void* self) {
    auto* au = static_cast<VtAudioUnit*>(self);
    if (au->in_fmt.mChannelsPerFrame != 1 && au->in_fmt.mChannelsPerFrame != 2) {
        return kAudioUnitErr_FormatNotSupported;
    }
    if (au->out_fmt.mChannelsPerFrame != 1 && au->out_fmt.mChannelsPerFrame != 2) {
        return kAudioUnitErr_FormatNotSupported;
    }
    au->cfg.sample_rate = static_cast<float>(au->out_fmt.mSampleRate);
    au->engine.configure(au->cfg);
    for (UInt32 i = 1; i < kParamCount; ++i) {
        au->apply_param(static_cast<AudioUnitParameterID>(i), au->params[i]);
    }
    au->initialized = 1;
    return noErr;
}

OSStatus vt_uninitialize(void* self) {
    auto* au = static_cast<VtAudioUnit*>(self);
    au->initialized = 0;
    return noErr;
}

OSStatus vt_reset(void* self, AudioUnitScope /*inScope*/, AudioUnitElement /*inElem*/) {
    auto* au = static_cast<VtAudioUnit*>(self);
    au->engine.reset();
    return noErr;
}

OSStatus vt_get_prop_info(void* /*self*/, AudioUnitPropertyID id, AudioUnitScope scope,
                          AudioUnitElement elem, UInt32* out_size, Boolean* out_writable) {
    if (out_writable) *out_writable = false;
    switch (id) {
        case kAudioUnitProperty_StreamFormat:
            if (elem != 0) return kAudioUnitErr_InvalidElement;
            if (scope != kAudioUnitScope_Input && scope != kAudioUnitScope_Output) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(AudioStreamBasicDescription);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_SetRenderCallback:
            if (scope != kAudioUnitScope_Input) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(AURenderCallbackStruct);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_MakeConnection:
            if (scope != kAudioUnitScope_Input) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(AudioUnitConnection);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_MaximumFramesPerSlice:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(UInt32);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_SampleRate:
            if (scope != kAudioUnitScope_Global && scope != kAudioUnitScope_Input && scope != kAudioUnitScope_Output) {
                return kAudioUnitErr_InvalidScope;
            }
            if (out_size) *out_size = sizeof(Float64);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_Latency:
        case kAudioUnitProperty_TailTime:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(Float64);
            return noErr;
        case kAudioUnitProperty_BypassEffect:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(UInt32);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_ElementCount:
            if (out_size) *out_size = sizeof(UInt32);
            return noErr;
        case kAudioUnitProperty_SupportedNumChannels:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = 3 * sizeof(AUChannelInfo);
            return noErr;
        case kAudioUnitProperty_ParameterList:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = kParamCount * sizeof(AudioUnitParameterID);
            return noErr;
        case kAudioUnitProperty_ParameterInfo:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(AudioUnitParameterInfo);
            return noErr;
        case kAudioUnitProperty_ParameterValueStrings:
            if (scope != kAudioUnitScope_Global || (elem != kParamPreset && elem != kParamVoice)) {
                return kAudioUnitErr_InvalidProperty;
            }
            if (out_size) *out_size = sizeof(CFArrayRef);
            return noErr;
        case kAudioUnitProperty_ParameterStringFromValue:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(AudioUnitParameterStringFromValue);
            return noErr;
        case kAudioUnitProperty_PresentPreset:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(AUPreset);
            if (out_writable) *out_writable = true;
            return noErr;
        case kAudioUnitProperty_ClassInfo:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (out_size) *out_size = sizeof(CFPropertyListRef);
            if (out_writable) *out_writable = true;
            return noErr;
        default:
            return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus vt_get_prop(void* self, AudioUnitPropertyID id, AudioUnitScope scope,
                     AudioUnitElement elem, void* out_data, UInt32* io_size) {
    auto* au = static_cast<VtAudioUnit*>(self);
    if (!out_data || !io_size) return kAudio_ParamError;

    switch (id) {
        case kAudioUnitProperty_StreamFormat:
            if (elem != 0) return kAudioUnitErr_InvalidElement;
            if (*io_size < sizeof(AudioStreamBasicDescription)) return kAudio_ParamError;
            if (scope == kAudioUnitScope_Input) *static_cast<AudioStreamBasicDescription*>(out_data) = au->in_fmt;
            else if (scope == kAudioUnitScope_Output) *static_cast<AudioStreamBasicDescription*>(out_data) = au->out_fmt;
            else return kAudioUnitErr_InvalidScope;
            *io_size = sizeof(AudioStreamBasicDescription);
            return noErr;
        case kAudioUnitProperty_MaximumFramesPerSlice:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            *static_cast<UInt32*>(out_data) = au->max_frames;
            *io_size = sizeof(UInt32);
            return noErr;
        case kAudioUnitProperty_SampleRate:
            *static_cast<Float64*>(out_data) = (scope == kAudioUnitScope_Input) ? au->in_fmt.mSampleRate : au->out_fmt.mSampleRate;
            *io_size = sizeof(Float64);
            return noErr;
        case kAudioUnitProperty_Latency:
        case kAudioUnitProperty_TailTime:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            *static_cast<Float64*>(out_data) = 0.0;
            *io_size = sizeof(Float64);
            return noErr;
        case kAudioUnitProperty_BypassEffect:
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            *static_cast<UInt32*>(out_data) = (au->params[kParamBypass] >= 0.5f) ? 1u : 0u;
            *io_size = sizeof(UInt32);
            return noErr;
        case kAudioUnitProperty_ElementCount:
            *static_cast<UInt32*>(out_data) = 1u;
            *io_size = sizeof(UInt32);
            return noErr;
        case kAudioUnitProperty_SupportedNumChannels: {
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (*io_size < 3 * sizeof(AUChannelInfo)) return kAudio_ParamError;
            auto* ci = static_cast<AUChannelInfo*>(out_data);
            ci[0] = AUChannelInfo{1, 1};
            ci[1] = AUChannelInfo{1, 2};
            ci[2] = AUChannelInfo{2, 2};
            *io_size = 3 * sizeof(AUChannelInfo);
            return noErr;
        }
        case kAudioUnitProperty_ParameterList: {
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (*io_size < kParamCount * sizeof(AudioUnitParameterID)) return kAudio_ParamError;
            auto* ids = static_cast<AudioUnitParameterID*>(out_data);
            for (UInt32 i = 0; i < kParamCount; ++i) ids[i] = i;
            *io_size = kParamCount * sizeof(AudioUnitParameterID);
            return noErr;
        }
        case kAudioUnitProperty_ParameterInfo: {
            if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
            if (elem >= kParamCount || *io_size < sizeof(AudioUnitParameterInfo)) return kAudioUnitErr_InvalidParameter;
            auto* pi = static_cast<AudioUnitParameterInfo*>(out_data);
            std::memset(pi, 0, sizeof(*pi));
            const auto& sp = kParamSpecs[elem];
            std::strncpy(pi->name, sp.name, sizeof(pi->name) - 1);
            pi->cfNameString = CFStringCreateWithCString(kCFAllocatorDefault, sp.name, kCFStringEncodingUTF8);
            pi->flags = kAudioUnitParameterFlag_IsWritable | kAudioUnitParameterFlag_IsReadable |
                        kAudioUnitParameterFlag_HasCFNameString;
            pi->unit = sp.unit;
            pi->minValue = sp.min_val;
            pi->maxValue = sp.max_val;
            pi->defaultValue = sp.def_val;
            if (elem == kParamPreset || elem == kParamVoice) {
                pi->flags |= kAudioUnitParameterFlag_ValuesHaveStrings;
            }
            *io_size = sizeof(AudioUnitParameterInfo);
            return noErr;
        }
        case kAudioUnitProperty_ParameterValueStrings: {
            CFMutableArrayRef arr = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
            if (elem == kParamPreset) {
                for (const auto& info : vt::list_preset_infos()) {
                    CFStringRef s = CFStringCreateWithCString(kCFAllocatorDefault, info.name, kCFStringEncodingUTF8);
                    CFArrayAppendValue(arr, s);
                    CFRelease(s);
                }
            } else if (elem == kParamVoice) {
                for (const char* v : kVoiceLabels) {
                    CFStringRef s = CFStringCreateWithCString(kCFAllocatorDefault, v, kCFStringEncodingUTF8);
                    CFArrayAppendValue(arr, s);
                    CFRelease(s);
                }
            } else {
                CFRelease(arr);
                return kAudioUnitErr_InvalidProperty;
            }
            *static_cast<CFArrayRef*>(out_data) = arr;
            *io_size = sizeof(CFArrayRef);
            return noErr;
        }
        case kAudioUnitProperty_ParameterStringFromValue: {
            if (scope != kAudioUnitScope_Global || *io_size < sizeof(AudioUnitParameterStringFromValue)) {
                return kAudio_ParamError;
            }
            auto* sv = static_cast<AudioUnitParameterStringFromValue*>(out_data);
            const Float32 v = sv->inValue ? *sv->inValue : au->params[sv->inParamID];
            if (sv->inParamID == kParamPreset) {
                const auto& infos = vt::list_preset_infos();
                const size_t idx = std::min(infos.size() - 1, static_cast<size_t>(std::max(0L, std::lround(v))));
                sv->outString = CFStringCreateWithCString(kCFAllocatorDefault, infos[idx].name, kCFStringEncodingUTF8);
            } else if (sv->inParamID == kParamVoice) {
                const size_t idx = std::min<size_t>(4, static_cast<size_t>(std::max(0L, std::lround(v))));
                sv->outString = CFStringCreateWithCString(kCFAllocatorDefault, kVoiceLabels[idx], kCFStringEncodingUTF8);
            } else {
                sv->outString = CFStringCreateWithFormat(kCFAllocatorDefault, nullptr, CFSTR("%.2f"), v);
            }
            *io_size = sizeof(AudioUnitParameterStringFromValue);
            return noErr;
        }
        case kAudioUnitProperty_PresentPreset: {
            if (scope != kAudioUnitScope_Global || *io_size < sizeof(AUPreset)) return kAudio_ParamError;
            auto* p = static_cast<AUPreset*>(out_data);
            p->presetNumber = au->current_preset_num;
            const char* cname = au->custom_preset_name.empty() ? "default" : au->custom_preset_name.c_str();
            p->presetName = CFStringCreateWithCString(kCFAllocatorDefault, cname, kCFStringEncodingUTF8);
            *io_size = sizeof(AUPreset);
            return noErr;
        }
        case kAudioUnitProperty_ClassInfo: {
            if (scope != kAudioUnitScope_Global || *io_size < sizeof(CFPropertyListRef)) return kAudio_ParamError;
            CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
                kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            SInt32 version = 0;
            CFNumberRef vnum = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &version);
            CFDictionarySetValue(dict, CFSTR(kAUPresetVersionKey), vnum);
            CFRelease(vnum);
            OSType type = 'aufx', sub = 'VTrd', manu = 'ClBu';
            CFNumberRef nt = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &type);
            CFNumberRef ns = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &sub);
            CFNumberRef nm = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &manu);
            CFDictionarySetValue(dict, CFSTR(kAUPresetTypeKey), nt);
            CFDictionarySetValue(dict, CFSTR(kAUPresetSubtypeKey), ns);
            CFDictionarySetValue(dict, CFSTR(kAUPresetManufacturerKey), nm);
            CFRelease(nt); CFRelease(ns); CFRelease(nm);
            CFMutableDataRef pdata = CFDataCreateMutable(kCFAllocatorDefault, sizeof(au->params));
            CFDataAppendBytes(pdata, reinterpret_cast<const UInt8*>(au->params), sizeof(au->params));
            CFDictionarySetValue(dict, CFSTR(kAUPresetDataKey), pdata);
            CFRelease(pdata);
            {
                const char* cname = au->custom_preset_name.empty() ? "default" : au->custom_preset_name.c_str();
                CFStringRef pname = CFStringCreateWithCString(kCFAllocatorDefault, cname, kCFStringEncodingUTF8);
                CFDictionarySetValue(dict, CFSTR(kAUPresetNameKey), pname);
                CFRelease(pname);
            }
            *static_cast<CFPropertyListRef*>(out_data) = dict;
            *io_size = sizeof(CFPropertyListRef);
            return noErr;
        }
        default:
            return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus vt_set_prop(void* self, AudioUnitPropertyID id, AudioUnitScope scope,
                     AudioUnitElement elem, const void* in_data, UInt32 in_size) {
    auto* au = static_cast<VtAudioUnit*>(self);
    if (!in_data) return kAudio_ParamError;

    switch (id) {
        case kAudioUnitProperty_StreamFormat: {
            if (au->initialized) return kAudioUnitErr_Initialized;
            if (elem != 0 || in_size < sizeof(AudioStreamBasicDescription)) return kAudio_ParamError;
            const auto& f = *static_cast<const AudioStreamBasicDescription*>(in_data);
            if (f.mFormatID != kAudioFormatLinearPCM ||
                !(f.mFormatFlags & kAudioFormatFlagIsFloat) ||
                f.mChannelsPerFrame < 1 || f.mChannelsPerFrame > 2 ||
                f.mSampleRate < 8000.0 || f.mSampleRate > 192000.0) {
                return kAudioUnitErr_FormatNotSupported;
            }
            if (scope == kAudioUnitScope_Input) au->in_fmt = f;
            else if (scope == kAudioUnitScope_Output) au->out_fmt = f;
            else return kAudioUnitErr_InvalidScope;
            au->notify(id, scope, elem);
            return noErr;
        }
        case kAudioUnitProperty_SetRenderCallback:
            if (scope != kAudioUnitScope_Input || in_size < sizeof(AURenderCallbackStruct)) return kAudio_ParamError;
            au->input_cb = *static_cast<const AURenderCallbackStruct*>(in_data);
            au->use_conn = false;
            return noErr;
        case kAudioUnitProperty_MakeConnection: {
            if (scope != kAudioUnitScope_Input || in_size < sizeof(AudioUnitConnection)) return kAudio_ParamError;
            const auto& conn = *static_cast<const AudioUnitConnection*>(in_data);
            au->input_conn = conn;
            au->use_conn = (conn.sourceAudioUnit != nullptr);
            if (au->use_conn) {
                AudioStreamBasicDescription src_fmt{};
                UInt32 sz = sizeof(src_fmt);
                if (AudioUnitGetProperty(conn.sourceAudioUnit, kAudioUnitProperty_StreamFormat,
                                         kAudioUnitScope_Output, conn.sourceOutputNumber, &src_fmt, &sz) == noErr) {
                    au->in_fmt = src_fmt;
                }
            }
            return noErr;
        }
        case kAudioUnitProperty_MaximumFramesPerSlice:
            if (scope != kAudioUnitScope_Global || in_size < sizeof(UInt32)) return kAudio_ParamError;
            au->max_frames = std::clamp<UInt32>(*static_cast<const UInt32*>(in_data), 1, 16384);
            au->in_scratch[0].assign(au->max_frames, 0.0f);
            au->in_scratch[1].assign(au->max_frames, 0.0f);
            au->out_scratch[0].assign(au->max_frames, 0.0f);
            au->out_scratch[1].assign(au->max_frames, 0.0f);
            au->notify(id, scope, elem);
            return noErr;
        case kAudioUnitProperty_SampleRate: {
            if (in_size < sizeof(Float64)) return kAudio_ParamError;
            const Float64 sr = *static_cast<const Float64*>(in_data);
            if (sr < 8000.0 || sr > 192000.0) return kAudioUnitErr_FormatNotSupported;
            if (scope == kAudioUnitScope_Input || scope == kAudioUnitScope_Global) au->in_fmt.mSampleRate = sr;
            if (scope == kAudioUnitScope_Output || scope == kAudioUnitScope_Global) au->out_fmt.mSampleRate = sr;
            au->notify(id, scope, elem);
            return noErr;
        }
        case kAudioUnitProperty_BypassEffect:
            if (scope != kAudioUnitScope_Global || in_size < sizeof(UInt32)) return kAudio_ParamError;
            au->apply_param(kParamBypass, (*static_cast<const UInt32*>(in_data) != 0) ? 1.0f : 0.0f);
            au->notify(id, scope, elem);
            return noErr;
        case kAudioUnitProperty_PresentPreset: {
            if (scope != kAudioUnitScope_Global || in_size < sizeof(AUPreset)) return kAudio_ParamError;
            const auto& p = *static_cast<const AUPreset*>(in_data);
            if (p.presetNumber >= 0 && static_cast<size_t>(p.presetNumber) < vt::list_preset_infos().size()) {
                au->apply_param(kParamPreset, static_cast<Float32>(p.presetNumber));
                if (p.presetName != nullptr && CFGetTypeID(p.presetName) == CFStringGetTypeID()) {
                    char buf[256]{};
                    if (CFStringGetCString(p.presetName, buf, sizeof(buf), kCFStringEncodingUTF8) && buf[0] != '\0') {
                        au->custom_preset_name = buf;
                    }
                }
                au->notify(id, scope, elem);
            } else if (p.presetNumber < 0) {
                au->current_preset_num = p.presetNumber;
                if (p.presetName != nullptr && CFGetTypeID(p.presetName) == CFStringGetTypeID()) {
                    char buf[256]{};
                    if (CFStringGetCString(p.presetName, buf, sizeof(buf), kCFStringEncodingUTF8)) {
                        au->custom_preset_name = buf;
                    }
                }
                au->notify(id, scope, elem);
            }
            return noErr;
        }
        case kAudioUnitProperty_ClassInfo: {
            if (scope != kAudioUnitScope_Global || in_size < sizeof(CFPropertyListRef)) return kAudio_ParamError;
            CFDictionaryRef dict = *static_cast<const CFDictionaryRef*>(in_data);
            if (dict && CFGetTypeID(dict) == CFDictionaryGetTypeID()) {
                const auto* pdata = static_cast<CFDataRef>(CFDictionaryGetValue(dict, CFSTR(kAUPresetDataKey)));
                if (pdata && CFGetTypeID(pdata) == CFDataGetTypeID()) {
                    const size_t len = static_cast<size_t>(CFDataGetLength(pdata));
                    const size_t count = len / sizeof(Float32);
                    if (len % sizeof(Float32) == 0 && count >= 16) {
                        const size_t n = std::min<size_t>(count, kParamCount);
                        Float32 loaded[kParamCount]{};
                        for (UInt32 i = 0; i < kParamCount; ++i) loaded[i] = kParamSpecs[i].def_val;
                        CFDataGetBytes(pdata, CFRangeMake(0, static_cast<CFIndex>(n * sizeof(Float32))),
                                       reinterpret_cast<UInt8*>(loaded));
                        au->apply_preset_forced(loaded[0]);
                        for (UInt32 i = 1; i < kParamCount; ++i) {
                            if (i < n) au->apply_param(i, loaded[i]);
                        }
                    }
                }
                const auto* pname = static_cast<CFStringRef>(CFDictionaryGetValue(dict, CFSTR(kAUPresetNameKey)));
                if (pname && CFGetTypeID(pname) == CFStringGetTypeID()) {
                    char buf[256]{};
                    if (CFStringGetCString(pname, buf, sizeof(buf), kCFStringEncodingUTF8)) {
                        au->custom_preset_name = buf;
                    }
                }
            }
            return noErr;
        }
        default:
            return kAudioUnitErr_InvalidProperty;
    }
}

OSStatus vt_get_param(void* self, AudioUnitParameterID id, AudioUnitScope scope,
                      AudioUnitElement /*elem*/, AudioUnitParameterValue* out_val) {
    auto* au = static_cast<VtAudioUnit*>(self);
    if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
    if (id >= kParamCount || !out_val) return kAudioUnitErr_InvalidParameter;
    *out_val = au->params[id];
    return noErr;
}

OSStatus vt_set_param(void* self, AudioUnitParameterID id, AudioUnitScope scope,
                      AudioUnitElement /*elem*/, AudioUnitParameterValue val, UInt32 /*off*/) {
    auto* au = static_cast<VtAudioUnit*>(self);
    if (scope != kAudioUnitScope_Global) return kAudioUnitErr_InvalidScope;
    if (id >= kParamCount) return kAudioUnitErr_InvalidParameter;
    au->apply_param(id, val);
    return noErr;
}

OSStatus vt_schedule_params(void* self, const AudioUnitParameterEvent* events, UInt32 num_events) {
    auto* au = static_cast<VtAudioUnit*>(self);
    for (UInt32 i = 0; i < num_events; ++i) {
        if (events[i].eventType == kParameterEvent_Immediate) {
            au->apply_param(events[i].parameter, events[i].eventValues.immediate.value);
        }
    }
    return noErr;
}

OSStatus vt_render(void* self, AudioUnitRenderActionFlags* io_flags,
                   const AudioTimeStamp* in_ts, UInt32 /*out_bus*/,
                   UInt32 nframes, AudioBufferList* io_data) {
    auto* au = static_cast<VtAudioUnit*>(self);
    if (!au->initialized) return kAudioUnitErr_Uninitialized;
    if (!io_data || nframes == 0 || nframes > au->max_frames) return kAudio_ParamError;
    if (!au->use_conn && !au->input_cb.inputProc) return kAudioUnitErr_NoConnection;

    const UInt32 in_ch = au->in_fmt.mChannelsPerFrame;
    auto* in_abl = reinterpret_cast<AudioBufferList*>(au->abl_storage.data());
    in_abl->mNumberBuffers = in_ch;
    for (UInt32 c = 0; c < in_ch; ++c) {
        in_abl->mBuffers[c].mNumberChannels = 1;
        in_abl->mBuffers[c].mDataByteSize = nframes * sizeof(Float32);
        in_abl->mBuffers[c].mData = au->in_scratch[c].data();
    }

    AudioUnitRenderActionFlags in_flags = io_flags ? *io_flags : 0;
    const OSStatus err = au->use_conn
                             ? AudioUnitRender(au->input_conn.sourceAudioUnit, &in_flags, in_ts,
                                               au->input_conn.sourceOutputNumber, nframes, in_abl)
                             : au->input_cb.inputProc(au->input_cb.inputProcRefCon, &in_flags, in_ts, 0, nframes, in_abl);
    if (err != noErr) return err;

    const float* in0 = static_cast<const float*>(in_abl->mBuffers[0].mData);
    const float* in1 = (in_ch >= 2) ? static_cast<const float*>(in_abl->mBuffers[1].mData) : nullptr;
    if (!in0 || (in_ch >= 2 && !in1)) return kAudio_ParamError;

    float* out0 = static_cast<float*>(io_data->mBuffers[0].mData);
    if (!out0) {
        out0 = au->out_scratch[0].data();
        io_data->mBuffers[0].mData = out0;
        io_data->mBuffers[0].mDataByteSize = nframes * sizeof(Float32);
    }
    float* out1 = nullptr;
    if (io_data->mNumberBuffers >= 2) {
        out1 = static_cast<float*>(io_data->mBuffers[1].mData);
        if (!out1) {
            out1 = au->out_scratch[1].data();
            io_data->mBuffers[1].mData = out1;
            io_data->mBuffers[1].mDataByteSize = nframes * sizeof(Float32);
        }
    }

    for (UInt32 i = 0; i < nframes; ++i) {
        const float mono = in1 ? (0.5f * (in0[i] + in1[i])) : in0[i];
        const vt::StereoSample s = au->engine.process_sample(mono);
        if (out1) {
            out0[i] = s.l;
            out1[i] = s.r;
        } else {
            out0[i] = 0.5f * (s.l + s.r);
        }
    }
    return noErr;
}

OSStatus vt_add_prop_listener(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc proc, void* user) {
    auto* au = static_cast<VtAudioUnit*>(self);
    au->listeners.push_back(PropListener{id, proc, user});
    return noErr;
}

OSStatus vt_remove_prop_listener(void* self, AudioUnitPropertyID id, AudioUnitPropertyListenerProc proc, void* user) {
    auto* au = static_cast<VtAudioUnit*>(self);
    au->listeners.erase(
        std::remove_if(au->listeners.begin(), au->listeners.end(), [&](const PropListener& l) {
            return l.id == id && l.proc == proc && l.user == user;
        }),
        au->listeners.end());
    return noErr;
}

OSStatus vt_add_render_notify(void*, AURenderCallback, void*) { return noErr; }
OSStatus vt_remove_render_notify(void*, AURenderCallback, void*) { return noErr; }

AudioComponentMethod vt_lookup(SInt16 selector) {
    switch (selector) {
        case kAudioUnitInitializeSelect:                         return reinterpret_cast<AudioComponentMethod>(vt_initialize);
        case kAudioUnitUninitializeSelect:                       return reinterpret_cast<AudioComponentMethod>(vt_uninitialize);
        case kAudioUnitGetPropertyInfoSelect:                    return reinterpret_cast<AudioComponentMethod>(vt_get_prop_info);
        case kAudioUnitGetPropertySelect:                        return reinterpret_cast<AudioComponentMethod>(vt_get_prop);
        case kAudioUnitSetPropertySelect:                        return reinterpret_cast<AudioComponentMethod>(vt_set_prop);
        case kAudioUnitAddPropertyListenerSelect:                return reinterpret_cast<AudioComponentMethod>(vt_add_prop_listener);
        case kAudioUnitRemovePropertyListenerWithUserDataSelect: return reinterpret_cast<AudioComponentMethod>(vt_remove_prop_listener);
        case kAudioUnitAddRenderNotifySelect:                    return reinterpret_cast<AudioComponentMethod>(vt_add_render_notify);
        case kAudioUnitRemoveRenderNotifySelect:                 return reinterpret_cast<AudioComponentMethod>(vt_remove_render_notify);
        case kAudioUnitGetParameterSelect:                       return reinterpret_cast<AudioComponentMethod>(vt_get_param);
        case kAudioUnitSetParameterSelect:                       return reinterpret_cast<AudioComponentMethod>(vt_set_param);
        case kAudioUnitScheduleParametersSelect:                 return reinterpret_cast<AudioComponentMethod>(vt_schedule_params);
        case kAudioUnitRenderSelect:                             return reinterpret_cast<AudioComponentMethod>(vt_render);
        case kAudioUnitResetSelect:                              return reinterpret_cast<AudioComponentMethod>(vt_reset);
        default: return nullptr;
    }
}

}  // namespace

extern "C" __attribute__((visibility("default")))
void* VoiceTransducerAUFactory(const AudioComponentDescription* /*inDesc*/) {
    auto* au = new VtAudioUnit();
    au->iface.Open = vt_open;
    au->iface.Close = vt_close;
    au->iface.Lookup = vt_lookup;
    au->iface.reserved = nullptr;
    return &au->iface;
}
