// Implements the cross-platform multi-out VoiceTransducer.vst3 plugin (1 stereo in, 6 stereo stem outs) over the minimal MIT VST3 ABI.

#include "dsp/presets.hpp"
#include "dsp/transducer_engine.hpp"
#include "dsp/types.hpp"
#include "dsp/vt_c_api.h"
#include "vst3/vt_vst3_abi.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

using namespace vt::vst3;

enum ParamTag : ParamID {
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
    ParamID id;
    const char* title;
    const char* short_title;
    const char* units;
    int32 step_count;
    double min_val;
    double max_val;
    double def_val;
    int32 flags;
};

constexpr int32 kNumOutBuses = 6;
constexpr const char* kOutBusNames[kNumOutBuses] = {
    "Main Mix", "Kick", "Snare", "Hi-Hat", "Tonal/Drone", "Dry"
};
constexpr const char* kVoiceLabels[5] = {
    "Saw Formant", "Sub Bass", "Warm Keys", "Harmonic", "Drone Only"
};

constexpr uint32 kStateMagic = 0x56545333u;  // "VTS3"
constexpr uint32 kStateVersion = 1u;

const ParamSpec kParamSpecs[kParamCount] = {
    {kParamPreset,         "Preset",         "Preset",  "",   14,    0.0,   14.0,    0.0,  kParamCanAutomate | kParamIsList},
    {kParamVoice,          "Voice",          "Voice",   "",    4,    0.0,    4.0,    0.0,  kParamCanAutomate | kParamIsList},
    {kParamInputGainDb,    "Input Gain",     "InGain",  "dB",  0,  -24.0,   36.0,    0.0,  kParamCanAutomate},
    {kParamDryMix,         "Dry Mix",        "Dry",     "",    0,    0.0,    1.0,    0.0,  kParamCanAutomate},
    {kParamPercLevel,      "Perc Level",     "PercLvl", "",    0,    0.0,    2.0,    1.0,  kParamCanAutomate},
    {kParamTonalLevel,     "Tonal Level",    "TonLvl",  "",    0,    0.0,    2.0,    1.0,  kParamCanAutomate},
    {kParamSubLevel,       "Sub Level",      "SubLvl",  "",    0,    0.0,    2.0,    0.25, kParamCanAutomate},
    {kParamPercThresh,     "Perc Thresh",    "PercThr", "",    0,    0.1,    4.0,    1.0,  kParamCanAutomate},
    {kParamTonalThreshDb,  "Tonal Threshold","TonThr",  "dB",  0,  -80.0,  -10.0,  -50.0,  kParamCanAutomate},
    {kParamFormantShiftSt, "Formant Shift",  "Formant", "st",  0,  -12.0,   12.0,    0.0,  kParamCanAutomate},
    {kParamResonatorQ,     "Resonator Q",    "ResQ",    "",    0,    0.25,   4.0,    1.0,  kParamCanAutomate},
    {kParamBreathBypass,   "Breath Bypass",  "BreathB", "",    1,    0.0,    1.0,    0.0,  kParamCanAutomate},
    {kParamAllowOverlap,   "Allow Overlap",  "Overlap", "",    1,    0.0,    1.0,    0.0,  kParamCanAutomate},
    {kParamPercMute,       "Perc Mute",      "PMute",   "",    1,    0.0,    1.0,    0.0,  kParamCanAutomate},
    {kParamTonalMute,      "Tonal Mute",     "TMute",   "",    1,    0.0,    1.0,    0.0,  kParamCanAutomate},
    {kParamBypass,         "Bypass",         "Bypass",  "",    1,    0.0,    1.0,    0.0,  kParamCanAutomate | kParamIsBypass},
    {kParamOutputTrimDb,   "Output Trim",    "OutTrim", "dB",  0,  -24.0,   24.0,    0.0,  kParamCanAutomate},
    {kParamGateDb,         "Noise Gate",     "Gate",    "dB",  0,  -90.0,   -6.0,  -90.0,  kParamCanAutomate},
    {kParamHpfHz,          "Rumble HPF",     "HPF",     "Hz",  0,    5.0,  300.0,    5.0,  kParamCanAutomate},
    {kParamDroneHz,        "Drone Hz",       "DroneHz", "Hz",  0,   30.0, 1000.0,  130.81, kParamCanAutomate},
    {kParamDroneLevel,     "Drone Level",    "DroneLv", "",    0,    0.0,    1.0,    0.0,  kParamCanAutomate},
    {kParamKickHz,         "Kick Hz",        "KickHz",  "Hz",  0,   25.0,  120.0,   48.0,  kParamCanAutomate},
    {kParamKickDecayMs,    "Kick Decay",     "KickDec", "ms",  0,   30.0,  600.0,  140.0,  kParamCanAutomate},
    {kParamSnareHz,        "Snare Hz",       "SnrHz",   "Hz",  0,  100.0,  400.0,  185.0,  kParamCanAutomate},
    {kParamSnareDecayMs,   "Snare Decay",    "SnrDec",  "ms",  0,   20.0,  400.0,   75.0,  kParamCanAutomate},
    {kParamHatDecayMs,     "Hat Decay",      "HatDec",  "ms",  0,   10.0,  200.0,   38.0,  kParamCanAutomate},
    {kParamMinF0,          "Min F0",         "MinF0",   "Hz",  0,   30.0,  200.0,   75.0,  kParamCanAutomate},
    {kParamMaxF0,          "Max F0",         "MaxF0",   "Hz",  0,  200.0, 2000.0,  800.0,  kParamCanAutomate},
    {kParamVoicingDPrime,  "Voicing D'",     "DPrime",  "",    0,    0.20,   0.65,   0.30, kParamCanAutomate},
    {kParamBreathGain,     "Breath Gain",    "BreathG", "",    0,    0.0,    2.0,    1.0,  kParamCanAutomate},
};

void copy_ascii(char* dst, size_t cap, const char* src) noexcept {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i] != '\0'; ++i) dst[i] = src[i];
    }
    dst[i] = '\0';
}

void copy_utf16(String128 dst, const char* src) noexcept {
    size_t i = 0;
    if (src) {
        for (; i < 127 && src[i] != '\0'; ++i) dst[i] = static_cast<char16_t>(static_cast<unsigned char>(src[i]));
    }
    dst[i] = u'\0';
}

void utf16_to_ascii(const TChar* src, char* dst, size_t cap) noexcept {
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i] != u'\0'; ++i) {
            dst[i] = (src[i] < 128) ? static_cast<char>(src[i]) : '?';
        }
    }
    dst[i] = '\0';
}

double plain_to_norm(ParamID id, double plain) noexcept {
    if (id >= kParamCount) return 0.0;
    const auto& sp = kParamSpecs[id];
    const double span = sp.max_val - sp.min_val;
    if (span <= 0.0) return 0.0;
    return std::clamp((plain - sp.min_val) / span, 0.0, 1.0);
}

double norm_to_plain(ParamID id, double norm) noexcept {
    if (id >= kParamCount) return 0.0;
    const auto& sp = kParamSpecs[id];
    const double n = std::isfinite(norm) ? std::clamp(norm, 0.0, 1.0) : plain_to_norm(id, sp.def_val);
    const double raw = sp.min_val + n * (sp.max_val - sp.min_val);
    return (sp.step_count > 0) ? std::round(raw) : raw;
}

class VtVst3Effect final : public IComponent, public IAudioProcessor, public IEditController {
public:
    VtVst3Effect() noexcept {
        for (uint32 i = 0; i < kParamCount; ++i) {
            plain_params_[i] = kParamSpecs[i].def_val;
        }
        in_bus_active_ = true;
        for (int32 i = 0; i < kNumOutBuses; ++i) out_bus_active_[i] = true;
        cfg_.sample_rate = 48000.0f;
        engine_.configure(cfg_);
    }

    // FUnknown
    tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (uid_equal(_iid, kIidFUnknown.bytes) ||
            uid_equal(_iid, kIidIPluginBase.bytes) ||
            uid_equal(_iid, kIidIComponent.bytes)) {
            addRef();
            *obj = static_cast<IComponent*>(this);
            return kResultOk;
        }
        if (uid_equal(_iid, kIidIAudioProcessor.bytes)) {
            addRef();
            *obj = static_cast<IAudioProcessor*>(this);
            return kResultOk;
        }
        if (uid_equal(_iid, kIidIEditController.bytes)) {
            addRef();
            *obj = static_cast<IEditController*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }

    uint32 VT_VST3_CALL addRef() override {
        return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    uint32 VT_VST3_CALL release() override {
        const uint32 rem = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (rem == 0) delete this;
        return rem;
    }

    // IPluginBase
    tresult VT_VST3_CALL initialize(FUnknown* /*context*/) override {
        if (initialized_) return kResultOk;
        initialized_ = true;
        engine_.configure(cfg_);
        return kResultOk;
    }

    tresult VT_VST3_CALL terminate() override {
        initialized_ = false;
        active_ = false;
        processing_ = false;
        return kResultOk;
    }

    // IComponent
    tresult VT_VST3_CALL getControllerClassId(TUID classId) override {
        std::memcpy(classId, kVtComponentCid.bytes, 16);
        return kResultOk;
    }

    tresult VT_VST3_CALL setIoMode(int32 /*mode*/) override { return kResultOk; }

    int32 VT_VST3_CALL getBusCount(int32 type, int32 dir) override {
        if (type == kMediaAudio) {
            if (dir == kBusInput) return 1;
            if (dir == kBusOutput) return kNumOutBuses;
        } else if (type == kMediaEvent) {
            if (dir == kBusOutput) return 1;
        }
        return 0;
    }

    tresult VT_VST3_CALL getBusInfo(int32 type, int32 dir, int32 index, BusInfo& bus) override {
        std::memset(&bus, 0, sizeof(bus));
        if (type == kMediaEvent) {
            if (dir != kBusOutput || index != 0) return kInvalidArgument;
            bus.mediaType = kMediaEvent;
            bus.direction = kBusOutput;
            bus.channelCount = 16;
            bus.busType = kBusMain;
            bus.flags = kBusDefaultActive;
            copy_utf16(bus.name, "MIDI Out");
            return kResultOk;
        }
        if (type != kMediaAudio) return kInvalidArgument;
        bus.mediaType = kMediaAudio;
        bus.direction = dir;
        bus.channelCount = 2;
        bus.flags = kBusDefaultActive;
        if (dir == kBusInput) {
            if (index != 0) return kInvalidArgument;
            bus.busType = kBusMain;
            copy_utf16(bus.name, "Main In");
            return kResultOk;
        }
        if (dir == kBusOutput) {
            if (index < 0 || index >= kNumOutBuses) return kInvalidArgument;
            bus.busType = (index == 0) ? kBusMain : kBusAux;
            copy_utf16(bus.name, kOutBusNames[index]);
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult VT_VST3_CALL getRoutingInfo(RoutingInfo& inInfo, RoutingInfo& outInfo) override {
        if (inInfo.mediaType != kMediaAudio || inInfo.busIndex != 0) return kResultFalse;
        outInfo.mediaType = kMediaAudio;
        outInfo.busIndex = 0;
        outInfo.channel = inInfo.channel;
        return kResultOk;
    }

    tresult VT_VST3_CALL activateBus(int32 type, int32 dir, int32 index, TBool state) override {
        if (type == kMediaEvent) {
            if (dir != kBusOutput || index != 0) return kInvalidArgument;
            event_out_bus_active_ = (state != 0);
            return kResultOk;
        }
        if (type != kMediaAudio) return kInvalidArgument;
        if (dir == kBusInput) {
            if (index != 0) return kInvalidArgument;
            in_bus_active_ = (state != 0);
            return kResultOk;
        }
        if (dir == kBusOutput) {
            if (index < 0 || index >= kNumOutBuses) return kInvalidArgument;
            out_bus_active_[index] = (state != 0);
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult VT_VST3_CALL setActive(TBool state) override {
        active_ = (state != 0);
        if (active_) {
            cfg_.sample_rate = static_cast<float>(sample_rate_);
            engine_.configure(cfg_);
            for (uint32 i = 1; i < kParamCount; ++i) {
                apply_plain_param(i, plain_params_[i]);
            }
        }
        return kResultOk;
    }

    tresult VT_VST3_CALL setState(IBStream* state) override {
        if (!state) return kInvalidArgument;
        uint32 header[3]{};
        int32 read_bytes = 0;
        if (state->read(header, static_cast<int32>(sizeof(header)), &read_bytes) != kResultOk ||
            read_bytes != static_cast<int32>(sizeof(header))) {
            return kInternalError;
        }
        if (header[0] != kStateMagic || header[1] != kStateVersion) {
            return kInternalError;
        }
        const uint32 count = std::min<uint32>(header[2], kParamCount);
        double loaded[kParamCount]{};
        for (uint32 i = 0; i < kParamCount; ++i) loaded[i] = kParamSpecs[i].def_val;
        const int32 expected = static_cast<int32>(count * sizeof(double));
        if (state->read(loaded, expected, &read_bytes) != kResultOk || read_bytes != expected) {
            return kInternalError;
        }
        apply_preset_forced(loaded[kParamPreset]);
        for (uint32 i = 1; i < kParamCount; ++i) {
            if (i < count) apply_plain_param(i, loaded[i]);
        }
        return kResultOk;
    }

    tresult VT_VST3_CALL getState(IBStream* state) override {
        if (!state) return kInvalidArgument;
        const uint32 header[3] = {kStateMagic, kStateVersion, kParamCount};
        int32 written = 0;
        if (state->write(const_cast<uint32*>(header), static_cast<int32>(sizeof(header)), &written) != kResultOk ||
            written != static_cast<int32>(sizeof(header))) {
            return kInternalError;
        }
        const int32 bytes = static_cast<int32>(sizeof(plain_params_));
        if (state->write(plain_params_, bytes, &written) != kResultOk || written != bytes) {
            return kInternalError;
        }
        return kResultOk;
    }

    // IAudioProcessor
    tresult VT_VST3_CALL setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                            SpeakerArrangement* outputs, int32 numOuts) override {
        if (numIns != 1 || !inputs) return kResultFalse;
        if (inputs[0] != kSpeakerStereo && inputs[0] != kSpeakerMono) return kResultFalse;
        if (numOuts < 1 || numOuts > kNumOutBuses || !outputs) return kResultFalse;
        for (int32 i = 0; i < numOuts; ++i) {
            if (outputs[i] != kSpeakerStereo && outputs[i] != kSpeakerMono) return kResultFalse;
        }
        in_arr_ = inputs[0];
        for (int32 i = 0; i < numOuts; ++i) out_arr_[i] = outputs[i];
        return kResultOk;
    }

    tresult VT_VST3_CALL getBusArrangement(int32 dir, int32 index, SpeakerArrangement& arr) override {
        if (dir == kBusInput && index == 0) {
            arr = in_arr_;
            return kResultOk;
        }
        if (dir == kBusOutput && index >= 0 && index < kNumOutBuses) {
            arr = out_arr_[index];
            return kResultOk;
        }
        return kInvalidArgument;
    }

    tresult VT_VST3_CALL canProcessSampleSize(int32 symbolicSampleSize) override {
        return (symbolicSampleSize == kSample32) ? kResultTrue : kResultFalse;
    }

    uint32 VT_VST3_CALL getLatencySamples() override { return 0u; }

    tresult VT_VST3_CALL setupProcessing(ProcessSetup& setup) override {
        if (setup.symbolicSampleSize != kSample32) return kResultFalse;
        sample_rate_ = std::clamp(setup.sampleRate, static_cast<double>(vt::kMinSampleRate), static_cast<double>(vt::kMaxSampleRate));
        cfg_.sample_rate = static_cast<float>(sample_rate_);
        engine_.configure(cfg_);
        for (uint32 i = 1; i < kParamCount; ++i) {
            apply_plain_param(i, plain_params_[i]);
        }
        return kResultOk;
    }

    tresult VT_VST3_CALL setProcessing(TBool state) override {
        processing_ = (state != 0);
        if (processing_) {
            engine_.reset();
            kick_off_rem_ = 0;
            snare_off_rem_ = 0;
            hat_off_rem_ = 0;
        }
        return kResultOk;
    }

    tresult VT_VST3_CALL process(ProcessData& data) override {
        if (data.inputParameterChanges) {
            const int32 nparams = data.inputParameterChanges->getParameterCount();
            for (int32 p = 0; p < nparams; ++p) {
                IParamValueQueue* q = data.inputParameterChanges->getParameterData(p);
                if (!q) continue;
                const int32 npts = q->getPointCount();
                if (npts <= 0) continue;
                int32 sample_offset = 0;
                ParamValue val = 0.0;
                if (q->getPoint(npts - 1, sample_offset, val) == kResultOk) {
                    apply_plain_param(q->getParameterId(), norm_to_plain(q->getParameterId(), val));
                }
            }
        }

        if (data.numSamples <= 0) return kResultOk;
        if (data.symbolicSampleSize != kSample32) return kResultFalse;

        const bool has_in = in_bus_active_ && data.numInputs > 0 && data.inputs &&
                            data.inputs[0].numChannels > 0 && data.inputs[0].channelBuffers32 &&
                            data.inputs[0].channelBuffers32[0];
        const float* in0 = has_in ? data.inputs[0].channelBuffers32[0] : nullptr;
        const float* in1 = (has_in && data.inputs[0].numChannels >= 2) ? data.inputs[0].channelBuffers32[1] : nullptr;

        auto write_bus = [&](int32 bus_idx, const vt::StereoSample& s, int32 i) noexcept {
            if (bus_idx >= data.numOutputs || !data.outputs || !out_bus_active_[bus_idx]) return;
            const auto& ob = data.outputs[bus_idx];
            if (!ob.channelBuffers32 || ob.numChannels <= 0) return;
            if (ob.numChannels >= 2 && ob.channelBuffers32[0] && ob.channelBuffers32[1]) {
                ob.channelBuffers32[0][i] = s.l;
                ob.channelBuffers32[1][i] = s.r;
            } else if (ob.channelBuffers32[0]) {
                ob.channelBuffers32[0][i] = 0.5f * (s.l + s.r);
            }
        };

        const int32 drum_gate_frames = std::max<int32>(1, static_cast<int32>(std::lround(0.030 * sample_rate_)));
        auto emit_note_on = [&](int16 pitch, float vel, int32 offset) noexcept {
            if (!event_out_bus_active_ || !data.outputEvents) return;
            Event ev{};
            ev.busIndex = 0;
            ev.sampleOffset = offset;
            ev.ppqPosition = 0.0;
            ev.flags = kEventIsLive;
            ev.type = kNoteOnEvent;
            ev.noteOn.channel = 0;
            ev.noteOn.pitch = pitch;
            ev.noteOn.tuning = 0.0f;
            ev.noteOn.velocity = std::clamp(vel, 0.05f, 1.0f);
            ev.noteOn.length = drum_gate_frames;
            ev.noteOn.noteId = -1;
            (void)data.outputEvents->addEvent(ev);
        };
        auto emit_note_off = [&](int16 pitch, int32 offset) noexcept {
            if (!event_out_bus_active_ || !data.outputEvents) return;
            Event ev{};
            ev.busIndex = 0;
            ev.sampleOffset = offset;
            ev.ppqPosition = 0.0;
            ev.flags = kEventIsLive;
            ev.type = kNoteOffEvent;
            ev.noteOff.channel = 0;
            ev.noteOff.pitch = pitch;
            ev.noteOff.velocity = 0.0f;
            ev.noteOff.noteId = -1;
            ev.noteOff.tuning = 0.0f;
            (void)data.outputEvents->addEvent(ev);
        };

        for (int32 i = 0; i < data.numSamples; ++i) {
            if (kick_off_rem_ > 0 && --kick_off_rem_ == 0) emit_note_off(36, i);
            if (snare_off_rem_ > 0 && --snare_off_rem_ == 0) emit_note_off(38, i);
            if (hat_off_rem_ > 0 && --hat_off_rem_ == 0) emit_note_off(42, i);

            float mono = 0.0f;
            if (in0) {
                mono = in1 ? (0.5f * (in0[i] + in1[i])) : in0[i];
            }
            vt::StemOutputs st{};
            (void)engine_.process_sample_stems(mono, st);
            write_bus(0, st.mix, i);
            write_bus(1, st.kick, i);
            write_bus(2, st.snare, i);
            write_bus(3, st.hat, i);
            write_bus(4, st.tonal, i);
            write_bus(5, st.dry, i);

            const auto& pf = engine_.last_percussion();
            if (pf.triggered) {
                if (pf.drum == vt::DrumClass::Kick) {
                    if (kick_off_rem_ > 0) emit_note_off(36, i);
                    emit_note_on(36, pf.velocity, i);
                    kick_off_rem_ = drum_gate_frames;
                } else if (pf.drum == vt::DrumClass::Snare) {
                    if (snare_off_rem_ > 0) emit_note_off(38, i);
                    emit_note_on(38, pf.velocity, i);
                    snare_off_rem_ = drum_gate_frames;
                } else if (pf.drum == vt::DrumClass::HiHat) {
                    if (hat_off_rem_ > 0) emit_note_off(42, i);
                    emit_note_on(42, pf.velocity, i);
                    hat_off_rem_ = drum_gate_frames;
                }
            }
        }

        if (data.outputs) {
            for (int32 b = 0; b < data.numOutputs && b < kNumOutBuses; ++b) {
                data.outputs[b].silenceFlags = 0;
            }
        }
        return kResultOk;
    }

    uint32 VT_VST3_CALL getTailSamples() override { return kNoTail; }

    // IEditController
    tresult VT_VST3_CALL setComponentState(IBStream* state) override { return setState(state); }

    int32 VT_VST3_CALL getParameterCount() override { return kParamCount; }

    tresult VT_VST3_CALL getParameterInfo(int32 paramIndex, ParameterInfo& info) override {
        if (paramIndex < 0 || paramIndex >= static_cast<int32>(kParamCount)) return kInvalidArgument;
        std::memset(&info, 0, sizeof(info));
        const auto& sp = kParamSpecs[paramIndex];
        info.id = sp.id;
        copy_utf16(info.title, sp.title);
        copy_utf16(info.shortTitle, sp.short_title);
        copy_utf16(info.units, sp.units);
        info.stepCount = sp.step_count;
        info.defaultNormalizedValue = plain_to_norm(sp.id, sp.def_val);
        info.unitId = 0;
        info.flags = sp.flags;
        return kResultOk;
    }

    tresult VT_VST3_CALL getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) override {
        if (id >= kParamCount) return kInvalidArgument;
        const double plain = norm_to_plain(id, valueNormalized);
        char buf[64]{};
        if (id == kParamPreset) {
            const auto& infos = vt::list_preset_infos();
            const size_t idx = std::min(infos.size() - 1, static_cast<size_t>(std::max(0L, std::lround(plain))));
            copy_ascii(buf, sizeof(buf), infos[idx].name);
        } else if (id == kParamVoice) {
            const size_t idx = std::min<size_t>(4, static_cast<size_t>(std::max(0L, std::lround(plain))));
            copy_ascii(buf, sizeof(buf), kVoiceLabels[idx]);
        } else if (kParamSpecs[id].step_count == 1) {
            copy_ascii(buf, sizeof(buf), plain >= 0.5 ? "On" : "Off");
        } else {
            std::snprintf(buf, sizeof(buf), "%.2f", plain);
        }
        copy_utf16(string, buf);
        return kResultOk;
    }

    tresult VT_VST3_CALL getParamValueByString(ParamID id, TChar* string, ParamValue& valueNormalized) override {
        if (id >= kParamCount || !string) return kInvalidArgument;
        char buf[64]{};
        utf16_to_ascii(string, buf, sizeof(buf));
        if (id == kParamPreset) {
            const auto& infos = vt::list_preset_infos();
            for (size_t i = 0; i < infos.size(); ++i) {
                if (std::strcmp(buf, infos[i].name) == 0) {
                    valueNormalized = plain_to_norm(id, static_cast<double>(i));
                    return kResultOk;
                }
            }
            return kResultFalse;
        }
        if (id == kParamVoice) {
            for (size_t i = 0; i < 5; ++i) {
                if (std::strcmp(buf, kVoiceLabels[i]) == 0) {
                    valueNormalized = plain_to_norm(id, static_cast<double>(i));
                    return kResultOk;
                }
            }
        }
        if (kParamSpecs[id].step_count == 1) {
            if (std::strcmp(buf, "On") == 0 || std::strcmp(buf, "on") == 0) {
                valueNormalized = 1.0;
                return kResultOk;
            }
            if (std::strcmp(buf, "Off") == 0 || std::strcmp(buf, "off") == 0) {
                valueNormalized = 0.0;
                return kResultOk;
            }
        }
        char* end = nullptr;
        const double plain = std::strtod(buf, &end);
        if (end == buf || !std::isfinite(plain)) return kResultFalse;
        valueNormalized = plain_to_norm(id, plain);
        return kResultOk;
    }

    ParamValue VT_VST3_CALL normalizedParamToPlain(ParamID id, ParamValue valueNormalized) override {
        return norm_to_plain(id, valueNormalized);
    }

    ParamValue VT_VST3_CALL plainParamToNormalized(ParamID id, ParamValue plainValue) override {
        return plain_to_norm(id, plainValue);
    }

    ParamValue VT_VST3_CALL getParamNormalized(ParamID id) override {
        if (id >= kParamCount) return 0.0;
        return plain_to_norm(id, plain_params_[id]);
    }

    tresult VT_VST3_CALL setParamNormalized(ParamID id, ParamValue value) override {
        if (id >= kParamCount) return kInvalidArgument;
        apply_plain_param(id, norm_to_plain(id, value));
        return kResultOk;
    }

    tresult VT_VST3_CALL setComponentHandler(FUnknown* /*handler*/) override { return kResultOk; }

    FUnknown* VT_VST3_CALL createView(FIDString /*name*/) override { return nullptr; }

private:
    void apply_preset_forced(double val) noexcept {
        const auto& infos = vt::list_preset_infos();
        const size_t idx = std::min(infos.size() - 1, static_cast<size_t>(std::max(0L, std::lround(val))));
        last_preset_ = static_cast<double>(idx);
        plain_params_[kParamPreset] = last_preset_;
        vt::apply_preset(infos[idx].name, cfg_);
        engine_.set_dry_mix(cfg_.dry_mix);
        engine_.set_tonal_only(cfg_.tonal_only);
        engine_.set_perc_only(cfg_.perc_only);
        engine_.set_allow_overlap(cfg_.allow_overlap);
        engine_.set_voice(cfg_.voice);
        engine_.set_formant_shift(cfg_.formant_shift);
        engine_.set_resonator_q_scale(cfg_.resonator_q_scale);
        engine_.set_breath_gain(cfg_.breath_gain);
        engine_.set_breath_bypass(cfg_.breath_bypass);
        engine_.set_sub_level(cfg_.sub_level);
        engine_.set_drone(cfg_.drone_hz, cfg_.drone_level);
        engine_.set_perc_thresh(cfg_.perc_thresh_scale, cfg_.kick_thresh_scale, cfg_.snare_thresh_scale, cfg_.hat_thresh_scale);
        engine_.set_perc_cooldown_ms(cfg_.perc_cooldown_ms);
        engine_.set_drum_tuning(cfg_.kick_freq_hz, cfg_.kick_decay_ms, cfg_.snare_freq_hz, cfg_.snare_decay_ms, cfg_.hat_decay_ms);
        engine_.set_tonal_thresholds_db(cfg_.tonal_enter_db, cfg_.tonal_exit_db);
        engine_.set_voicing_d_prime_exit(cfg_.voicing_d_prime_exit);
        engine_.set_f0_range(cfg_.min_f0_hz, cfg_.max_f0_hz);
        plain_params_[kParamVoice] = static_cast<double>(cfg_.voice);
        plain_params_[kParamDryMix] = cfg_.dry_mix;
        plain_params_[kParamSubLevel] = cfg_.sub_level;
        plain_params_[kParamPercThresh] = cfg_.perc_thresh_scale;
        plain_params_[kParamTonalThreshDb] = cfg_.tonal_enter_db;
        plain_params_[kParamFormantShiftSt] = 12.0 * std::log2(std::max(0.5, static_cast<double>(cfg_.formant_shift)));
        plain_params_[kParamResonatorQ] = cfg_.resonator_q_scale;
        plain_params_[kParamBreathBypass] = cfg_.breath_bypass ? 1.0 : 0.0;
        plain_params_[kParamAllowOverlap] = cfg_.allow_overlap ? 1.0 : 0.0;
        plain_params_[kParamDroneHz] = cfg_.drone_hz > 0.0f ? cfg_.drone_hz : 130.81;
        plain_params_[kParamDroneLevel] = cfg_.drone_level;
        plain_params_[kParamKickHz] = cfg_.kick_freq_hz;
        plain_params_[kParamKickDecayMs] = cfg_.kick_decay_ms;
        plain_params_[kParamSnareHz] = cfg_.snare_freq_hz;
        plain_params_[kParamSnareDecayMs] = cfg_.snare_decay_ms;
        plain_params_[kParamHatDecayMs] = cfg_.hat_decay_ms;
        plain_params_[kParamMinF0] = cfg_.min_f0_hz;
        plain_params_[kParamMaxF0] = cfg_.max_f0_hz;
        plain_params_[kParamVoicingDPrime] = cfg_.voicing_d_prime_exit;
        plain_params_[kParamBreathGain] = cfg_.breath_gain;
    }

    void apply_plain_param(ParamID id, double v) noexcept {
        if (id >= kParamCount) return;
        const auto& sp = kParamSpecs[id];
        const double val = std::isfinite(v) ? std::clamp(v, sp.min_val, sp.max_val) : sp.def_val;
        const float f = static_cast<float>(val);
        plain_params_[id] = val;

        switch (id) {
            case kParamPreset:
                if (std::abs(val - last_preset_) > 0.4) apply_preset_forced(val);
                break;
            case kParamVoice:          engine_.set_voice(static_cast<vt::SynthVoice>(std::lround(val))); break;
            case kParamInputGainDb:    engine_.set_input_gain(vt::db_to_lin(f)); break;
            case kParamDryMix:         engine_.set_dry_mix(f); break;
            case kParamPercLevel:      engine_.set_perc_level(f); break;
            case kParamTonalLevel:     engine_.set_tonal_level(f); break;
            case kParamSubLevel:       engine_.set_sub_level(f); break;
            case kParamPercThresh:     engine_.set_perc_thresh(f, cfg_.kick_thresh_scale, cfg_.snare_thresh_scale, cfg_.hat_thresh_scale); break;
            case kParamTonalThreshDb:  engine_.set_tonal_thresholds_db(f, f - 4.0f); break;
            case kParamFormantShiftSt: engine_.set_formant_shift(std::pow(2.0f, f / 12.0f)); break;
            case kParamResonatorQ:     engine_.set_resonator_q_scale(f); break;
            case kParamBreathBypass:   engine_.set_breath_bypass(f >= 0.5f); break;
            case kParamAllowOverlap:   engine_.set_allow_overlap(f >= 0.5f); break;
            case kParamPercMute:       engine_.set_perc_mute(f >= 0.5f); break;
            case kParamTonalMute:      engine_.set_tonal_mute(f >= 0.5f); break;
            case kParamBypass:         engine_.set_bypass(f >= 0.5f); break;
            case kParamOutputTrimDb:   engine_.set_output_trim(vt::db_to_lin(f)); break;
            case kParamGateDb:         cfg_.noise_gate_db = f; engine_.set_noise_gate_db(f); break;
            case kParamHpfHz:          cfg_.wind_hpf_hz = f; engine_.set_wind_hpf_hz(f); break;
            case kParamDroneHz:        cfg_.drone_hz = f; engine_.set_drone(f, static_cast<float>(plain_params_[kParamDroneLevel])); break;
            case kParamDroneLevel:     cfg_.drone_level = f; engine_.set_drone(static_cast<float>(plain_params_[kParamDroneHz]), f); break;
            case kParamKickHz:         cfg_.kick_freq_hz = f; engine_.set_drum_tuning(f, static_cast<float>(plain_params_[kParamKickDecayMs]), static_cast<float>(plain_params_[kParamSnareHz]), static_cast<float>(plain_params_[kParamSnareDecayMs]), static_cast<float>(plain_params_[kParamHatDecayMs])); break;
            case kParamKickDecayMs:    cfg_.kick_decay_ms = f; engine_.set_drum_tuning(static_cast<float>(plain_params_[kParamKickHz]), f, static_cast<float>(plain_params_[kParamSnareHz]), static_cast<float>(plain_params_[kParamSnareDecayMs]), static_cast<float>(plain_params_[kParamHatDecayMs])); break;
            case kParamSnareHz:        cfg_.snare_freq_hz = f; engine_.set_drum_tuning(static_cast<float>(plain_params_[kParamKickHz]), static_cast<float>(plain_params_[kParamKickDecayMs]), f, static_cast<float>(plain_params_[kParamSnareDecayMs]), static_cast<float>(plain_params_[kParamHatDecayMs])); break;
            case kParamSnareDecayMs:   cfg_.snare_decay_ms = f; engine_.set_drum_tuning(static_cast<float>(plain_params_[kParamKickHz]), static_cast<float>(plain_params_[kParamKickDecayMs]), static_cast<float>(plain_params_[kParamSnareHz]), f, static_cast<float>(plain_params_[kParamHatDecayMs])); break;
            case kParamHatDecayMs:     cfg_.hat_decay_ms = f; engine_.set_drum_tuning(static_cast<float>(plain_params_[kParamKickHz]), static_cast<float>(plain_params_[kParamKickDecayMs]), static_cast<float>(plain_params_[kParamSnareHz]), static_cast<float>(plain_params_[kParamSnareDecayMs]), f); break;
            case kParamMinF0:          cfg_.min_f0_hz = f; engine_.set_f0_range(f, static_cast<float>(plain_params_[kParamMaxF0])); break;
            case kParamMaxF0:          cfg_.max_f0_hz = f; engine_.set_f0_range(static_cast<float>(plain_params_[kParamMinF0]), f); break;
            case kParamVoicingDPrime:  cfg_.voicing_d_prime_exit = f; engine_.set_voicing_d_prime_exit(f); break;
            case kParamBreathGain:     cfg_.breath_gain = f; engine_.set_breath_gain(f); break;
            default: break;
        }
    }

    std::atomic<uint32> ref_count_{1};
    vt::TransducerEngine engine_{};
    vt::EngineConfig cfg_{};
    double sample_rate_ = 48000.0;
    double plain_params_[kParamCount]{};
    double last_preset_ = 0.0;
    SpeakerArrangement in_arr_ = kSpeakerStereo;
    SpeakerArrangement out_arr_[kNumOutBuses] = {
        kSpeakerStereo, kSpeakerStereo, kSpeakerStereo, kSpeakerStereo, kSpeakerStereo, kSpeakerStereo
    };
    bool in_bus_active_ = true;
    bool out_bus_active_[kNumOutBuses] = {true, true, true, true, true, true};
    bool event_out_bus_active_ = true;
    int32 kick_off_rem_ = 0;
    int32 snare_off_rem_ = 0;
    int32 hat_off_rem_ = 0;
    bool initialized_ = false;
    bool active_ = false;
    bool processing_ = false;
};

class VtPluginFactory final : public IPluginFactory2 {
public:
    tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (uid_equal(_iid, kIidFUnknown.bytes) ||
            uid_equal(_iid, kIidIPluginFactory.bytes) ||
            uid_equal(_iid, kIidIPluginFactory2.bytes)) {
            addRef();
            *obj = static_cast<IPluginFactory2*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }

    uint32 VT_VST3_CALL addRef() override {
        return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    uint32 VT_VST3_CALL release() override {
        return ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    }

    tresult VT_VST3_CALL getFactoryInfo(PFactoryInfo* info) override {
        if (!info) return kInvalidArgument;
        std::memset(info, 0, sizeof(*info));
        copy_ascii(info->vendor, sizeof(info->vendor), "Clinton Burgos");
        copy_ascii(info->url, sizeof(info->url), "https://github.com/clintburgos/voice-transducer");
        copy_ascii(info->email, sizeof(info->email), "noreply@github.com");
        info->flags = kFactoryUnicode;
        return kResultOk;
    }

    int32 VT_VST3_CALL countClasses() override { return 1; }

    tresult VT_VST3_CALL getClassInfo(int32 index, PClassInfo* info) override {
        if (index != 0 || !info) return kInvalidArgument;
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, kVtComponentCid.bytes, 16);
        info->cardinality = kClassManyInstances;
        copy_ascii(info->category, sizeof(info->category), "Audio Module Class");
        copy_ascii(info->name, sizeof(info->name), "Voice Transducer");
        return kResultOk;
    }

    tresult VT_VST3_CALL getClassInfo2(int32 index, PClassInfo2* info) override {
        if (index != 0 || !info) return kInvalidArgument;
        std::memset(info, 0, sizeof(*info));
        std::memcpy(info->cid, kVtComponentCid.bytes, 16);
        info->cardinality = kClassManyInstances;
        copy_ascii(info->category, sizeof(info->category), "Audio Module Class");
        copy_ascii(info->name, sizeof(info->name), "Voice Transducer");
        info->classFlags = kSimpleModeSupported;
        copy_ascii(info->subCategories, sizeof(info->subCategories), "Fx|Pitch Shift|Generator");
        copy_ascii(info->vendor, sizeof(info->vendor), "Clinton Burgos");
        copy_ascii(info->version, sizeof(info->version), VT_VERSION_STRING);
        copy_ascii(info->sdkVersion, sizeof(info->sdkVersion), "VST 3.7.0");
        return kResultOk;
    }

    tresult VT_VST3_CALL createInstance(FIDString cid, FIDString _iid, void** obj) override {
        if (!cid || !_iid || !obj) return kInvalidArgument;
        if (!uid_equal(cid, kVtComponentCid.bytes)) {
            *obj = nullptr;
            return kNoInterface;
        }
        auto* fx = new VtVst3Effect();
        const tresult res = fx->queryInterface(reinterpret_cast<const int8_t*>(_iid), obj);
        fx->release();
        return res;
    }

private:
    std::atomic<uint32> ref_count_{1};
};

VtPluginFactory g_factory;

}  // namespace

extern "C" {

VT_VST3_EXPORT IPluginFactory* VT_VST3_CALL GetPluginFactory() {
    g_factory.addRef();
    return &g_factory;
}

#if defined(__APPLE__)
VT_VST3_EXPORT bool bundleEntry(void* /*bundleRef*/) { return true; }
VT_VST3_EXPORT bool bundleExit() { return true; }
#elif defined(_WIN32)
VT_VST3_EXPORT bool VT_VST3_CALL InitDll() { return true; }
VT_VST3_EXPORT bool VT_VST3_CALL ExitDll() { return true; }
#else
VT_VST3_EXPORT bool ModuleEntry(void* /*sharedLibHandle*/) { return true; }
VT_VST3_EXPORT bool ModuleExit() { return true; }
#endif

}  // extern "C"
