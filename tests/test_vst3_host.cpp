// Validates VoiceTransducer.vst3 via dynamic loading, 6-bus multi-out activation, 30-param/state round-trip, and causal rendering.

#include "test_common.hpp"
#include "vst3/vt_vst3_abi.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
  #define NOMINMAX
  #endif
  #include <windows.h>
#else
  #include <dlfcn.h>
#endif

namespace {

using namespace vt::vst3;

class MemStream final : public IBStream {
public:
    tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (uid_equal(_iid, kIidFUnknown.bytes) || uid_equal(_iid, kIidIBStream.bytes)) {
            ++refs_;
            *obj = static_cast<IBStream*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 VT_VST3_CALL addRef() override { return ++refs_; }
    uint32 VT_VST3_CALL release() override { return --refs_; }

    tresult VT_VST3_CALL read(void* buffer, int32 numBytes, int32* numBytesRead) override {
        if (!buffer || numBytes < 0) return kInvalidArgument;
        const size_t avail = (pos_ < data_.size()) ? (data_.size() - pos_) : 0;
        const size_t n = std::min(avail, static_cast<size_t>(numBytes));
        if (n > 0) std::memcpy(buffer, data_.data() + pos_, n);
        pos_ += n;
        if (numBytesRead) *numBytesRead = static_cast<int32>(n);
        return kResultOk;
    }

    tresult VT_VST3_CALL write(void* buffer, int32 numBytes, int32* numBytesWritten) override {
        if (!buffer || numBytes < 0) return kInvalidArgument;
        const size_t n = static_cast<size_t>(numBytes);
        if (pos_ + n > data_.size()) data_.resize(pos_ + n);
        std::memcpy(data_.data() + pos_, buffer, n);
        pos_ += n;
        if (numBytesWritten) *numBytesWritten = static_cast<int32>(n);
        return kResultOk;
    }

    tresult VT_VST3_CALL seek(int64 pos, int32 mode, int64* result) override {
        int64 target = 0;
        if (mode == kSeekSet) target = pos;
        else if (mode == kSeekCur) target = static_cast<int64>(pos_) + pos;
        else if (mode == kSeekEnd) target = static_cast<int64>(data_.size()) + pos;
        else return kInvalidArgument;
        if (target < 0) return kInvalidArgument;
        pos_ = static_cast<size_t>(target);
        if (result) *result = static_cast<int64>(pos_);
        return kResultOk;
    }

    tresult VT_VST3_CALL tell(int64* pos) override {
        if (!pos) return kInvalidArgument;
        *pos = static_cast<int64>(pos_);
        return kResultOk;
    }

    void rewind() noexcept { pos_ = 0; }
    size_t size() const noexcept { return data_.size(); }

private:
    uint32 refs_ = 1;
    std::vector<uint8_t> data_;
    size_t pos_ = 0;
};

class SingleParamQueue final : public IParamValueQueue {
public:
    SingleParamQueue(ParamID id, int32 offset, ParamValue value)
        : id_(id), offset_(offset), value_(value) {}
    tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (uid_equal(_iid, kIidFUnknown.bytes) || uid_equal(_iid, kIidIParamValueQueue.bytes)) {
            ++refs_;
            *obj = static_cast<IParamValueQueue*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 VT_VST3_CALL addRef() override { return ++refs_; }
    uint32 VT_VST3_CALL release() override { return --refs_; }
    ParamID VT_VST3_CALL getParameterId() override { return id_; }
    int32 VT_VST3_CALL getPointCount() override { return 1; }
    tresult VT_VST3_CALL getPoint(int32 index, int32& sampleOffset, ParamValue& value) override {
        if (index != 0) return kInvalidArgument;
        sampleOffset = offset_;
        value = value_;
        return kResultOk;
    }
    tresult VT_VST3_CALL addPoint(int32, ParamValue, int32&) override { return kNotImplemented; }

private:
    uint32 refs_ = 1;
    ParamID id_;
    int32 offset_;
    ParamValue value_;
};

class SingleParamChanges final : public IParameterChanges {
public:
    explicit SingleParamChanges(SingleParamQueue* q) : q_(q) {}
    tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (uid_equal(_iid, kIidFUnknown.bytes) || uid_equal(_iid, kIidIParameterChanges.bytes)) {
            ++refs_;
            *obj = static_cast<IParameterChanges*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 VT_VST3_CALL addRef() override { return ++refs_; }
    uint32 VT_VST3_CALL release() override { return --refs_; }
    int32 VT_VST3_CALL getParameterCount() override { return q_ ? 1 : 0; }
    IParamValueQueue* VT_VST3_CALL getParameterData(int32 index) override { return (index == 0) ? q_ : nullptr; }
    IParamValueQueue* VT_VST3_CALL addParameterData(const ParamID&, int32&) override { return nullptr; }

private:
    uint32 refs_ = 1;
    SingleParamQueue* q_;
};

using GetFactoryFn = IPluginFactory* (VT_VST3_CALL*)();

std::string default_binary_path() {
#if defined(__APPLE__)
    return "dist/VoiceTransducer.vst3/Contents/MacOS/VoiceTransducer";
#elif defined(_WIN32)
    return "VoiceTransducer.vst3/Contents/x86_64-win/VoiceTransducer.vst3";
#else
    return "VoiceTransducer.vst3/Contents/x86_64-linux/VoiceTransducer.so";
#endif
}

struct DynLib {
#if defined(_WIN32)
    HMODULE h = nullptr;
    bool open(const std::string& p) { h = LoadLibraryA(p.c_str()); return h != nullptr; }
    void* sym(const char* name) { return reinterpret_cast<void*>(GetProcAddress(h, name)); }
    void close() { if (h) { FreeLibrary(h); h = nullptr; } }
#else
    void* h = nullptr;
    bool open(const std::string& p) { h = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL); return h != nullptr; }
    void* sym(const char* name) { return dlsym(h, name); }
    void close() { if (h) { dlclose(h); h = nullptr; } }
#endif
    ~DynLib() { close(); }
};

class MockEventList final : public IEventList {
public:
    tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) override {
        if (!obj) return kInvalidArgument;
        if (uid_equal(_iid, kIidFUnknown.bytes) || uid_equal(_iid, kIidIEventList.bytes)) {
            ++refs_;
            *obj = static_cast<IEventList*>(this);
            return kResultOk;
        }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 VT_VST3_CALL addRef() override { return ++refs_; }
    uint32 VT_VST3_CALL release() override { return --refs_; }
    int32 VT_VST3_CALL getEventCount() override { return static_cast<int32>(events_.size()); }
    tresult VT_VST3_CALL getEvent(int32 index, Event& e) override {
        if (index < 0 || static_cast<size_t>(index) >= events_.size()) return kInvalidArgument;
        e = events_[static_cast<size_t>(index)];
        return kResultOk;
    }
    tresult VT_VST3_CALL addEvent(Event& e) override {
        events_.push_back(e);
        return kResultOk;
    }
    void clear() { events_.clear(); }
    const std::vector<Event>& events() const { return events_; }

private:
    uint32 refs_ = 1;
    std::vector<Event> events_;
};

void render_block_6out(IAudioProcessor* proc, const std::vector<float>& in_mono,
                       std::vector<std::vector<float>>& out_mix_l,
                       std::vector<std::vector<float>>& out_kick_l,
                       std::vector<std::vector<float>>& out_tonal_l,
                       double sr, int32 block_size,
                       std::vector<Event>* captured_events = nullptr) {
    const int32 total = static_cast<int32>(in_mono.size());
    out_mix_l.assign(1, std::vector<float>(total, 0.0f));
    out_kick_l.assign(1, std::vector<float>(total, 0.0f));
    out_tonal_l.assign(1, std::vector<float>(total, 0.0f));

    std::vector<float> in_l(block_size, 0.0f), in_r(block_size, 0.0f);
    std::vector<float> out_l[6], out_r[6];
    float* out_ptrs[6][2]{};
    AudioBusBuffers out_buses[6]{};
    for (int b = 0; b < 6; ++b) {
        out_l[b].assign(block_size, 0.0f);
        out_r[b].assign(block_size, 0.0f);
        out_ptrs[b][0] = out_l[b].data();
        out_ptrs[b][1] = out_r[b].data();
        out_buses[b].numChannels = 2;
        out_buses[b].channelBuffers32 = out_ptrs[b];
    }
    float* in_ptrs[2] = {in_l.data(), in_r.data()};
    AudioBusBuffers in_bus{};
    in_bus.numChannels = 2;
    in_bus.channelBuffers32 = in_ptrs;

    ProcessSetup setup{kRealtime, kSample32, block_size, sr};
    VT_CHECK(proc->setupProcessing(setup) == kResultOk);
    VT_CHECK(proc->setProcessing(1) == kResultOk);

    for (int32 pos = 0; pos < total; pos += block_size) {
        const int32 n = std::min(block_size, total - pos);
        for (int32 i = 0; i < n; ++i) {
            in_l[i] = in_mono[pos + i];
            in_r[i] = in_mono[pos + i];
        }
        MockEventList ev_list;
        ProcessData pd{};
        pd.processMode = kRealtime;
        pd.symbolicSampleSize = kSample32;
        pd.numSamples = n;
        pd.numInputs = 1;
        pd.numOutputs = 6;
        pd.inputs = &in_bus;
        pd.outputs = out_buses;
        pd.outputEvents = &ev_list;
        VT_CHECK(proc->process(pd) == kResultOk);
        if (captured_events) {
            for (const auto& ev : ev_list.events()) {
                VT_CHECK(ev.sampleOffset >= 0 && ev.sampleOffset < n);
                Event abs_ev = ev;
                abs_ev.sampleOffset += pos;
                captured_events->push_back(abs_ev);
            }
        }
        for (int32 i = 0; i < n; ++i) {
            for (int b = 0; b < 6; ++b) {
                VT_CHECK(std::isfinite(out_l[b][i]) && std::abs(out_l[b][i]) <= 1.0001f);
                VT_CHECK(std::isfinite(out_r[b][i]) && std::abs(out_r[b][i]) <= 1.0001f);
            }
            out_mix_l[0][pos + i] = out_l[0][i];
            out_kick_l[0][pos + i] = out_l[1][i];
            out_tonal_l[0][pos + i] = out_l[4][i];
        }
    }
    VT_CHECK(proc->setProcessing(0) == kResultOk);
}

}  // namespace

int main(int argc, char* argv[]) {
    const std::string path = (argc > 1) ? argv[1] : default_binary_path();
    std::printf("  [VST3] Loading: %s\n", path.c_str());

    DynLib lib;
    VT_CHECK_MSG(lib.open(path), "Failed to dynamically load VST3 binary: %s", path.c_str());

#if defined(__APPLE__)
    auto entry = reinterpret_cast<bool (*)(void*)>(lib.sym("bundleEntry"));
    auto exit_fn = reinterpret_cast<bool (*)()>(lib.sym("bundleExit"));
    VT_CHECK_MSG(entry != nullptr && exit_fn != nullptr, "Missing macOS bundleEntry/bundleExit symbols");
    VT_CHECK(entry(nullptr));
#elif defined(_WIN32)
    auto entry = reinterpret_cast<bool (VT_VST3_CALL*)()>(lib.sym("InitDll"));
    auto exit_fn = reinterpret_cast<bool (VT_VST3_CALL*)()>(lib.sym("ExitDll"));
    VT_CHECK_MSG(entry != nullptr && exit_fn != nullptr, "Missing Windows InitDll/ExitDll symbols");
    VT_CHECK(entry());
#else
    auto entry = reinterpret_cast<bool (*)(void*)>(lib.sym("ModuleEntry"));
    auto exit_fn = reinterpret_cast<bool (*)()>(lib.sym("ModuleExit"));
    VT_CHECK_MSG(entry != nullptr && exit_fn != nullptr, "Missing Linux ModuleEntry/ModuleExit symbols");
    VT_CHECK(entry(lib.h));
#endif

    auto get_factory = reinterpret_cast<GetFactoryFn>(lib.sym("GetPluginFactory"));
    VT_CHECK_MSG(get_factory != nullptr, "Missing GetPluginFactory export");

    IPluginFactory* factory = get_factory();
    VT_CHECK(factory != nullptr);
    PFactoryInfo finfo{};
    VT_CHECK(factory->getFactoryInfo(&finfo) == kResultOk);
    VT_CHECK(factory->countClasses() == 1);
    PClassInfo cinfo{};
    VT_CHECK(factory->getClassInfo(0, &cinfo) == kResultOk);
    VT_CHECK(std::strcmp(cinfo.category, "Audio Module Class") == 0);

    IPluginFactory2* factory2 = nullptr;
    VT_CHECK(factory->queryInterface(kIidIPluginFactory2.bytes, reinterpret_cast<void**>(&factory2)) == kResultOk);
    PClassInfo2 cinfo2{};
    VT_CHECK(factory2->getClassInfo2(0, &cinfo2) == kResultOk);
    VT_CHECK_MSG(std::strcmp(cinfo2.version, "1.1.0") == 0, "Expected VST3 version 1.1.0, got '%s'", cinfo2.version);
    factory2->release();

    IComponent* comp = nullptr;
    VT_CHECK(factory->createInstance(reinterpret_cast<FIDString>(cinfo.cid),
                                     reinterpret_cast<FIDString>(kIidIComponent.bytes),
                                     reinterpret_cast<void**>(&comp)) == kResultOk);
    VT_CHECK(comp->initialize(nullptr) == kResultOk);

    VT_CHECK(comp->getBusCount(kMediaAudio, kBusInput) == 1);
    VT_CHECK(comp->getBusCount(kMediaAudio, kBusOutput) == 6);
    VT_CHECK(comp->getBusCount(kMediaEvent, kBusInput) == 0);
    VT_CHECK(comp->getBusCount(kMediaEvent, kBusOutput) == 1);
    BusInfo ev_bi{};
    VT_CHECK(comp->getBusInfo(kMediaEvent, kBusOutput, 0, ev_bi) == kResultOk);
    VT_CHECK(ev_bi.mediaType == kMediaEvent && ev_bi.channelCount == 16);
    VT_CHECK(comp->activateBus(kMediaEvent, kBusOutput, 0, 1) == kResultOk);
    for (int32 b = 0; b < 6; ++b) {
        BusInfo bi{};
        VT_CHECK(comp->getBusInfo(kMediaAudio, kBusOutput, b, bi) == kResultOk);
        VT_CHECK(bi.channelCount == 2);
        VT_CHECK(comp->activateBus(kMediaAudio, kBusOutput, b, 1) == kResultOk);
    }
    VT_CHECK(comp->activateBus(kMediaAudio, kBusInput, 0, 1) == kResultOk);

    IAudioProcessor* proc = nullptr;
    IEditController* ctrl = nullptr;
    VT_CHECK(comp->queryInterface(kIidIAudioProcessor.bytes, reinterpret_cast<void**>(&proc)) == kResultOk);
    VT_CHECK(comp->queryInterface(kIidIEditController.bytes, reinterpret_cast<void**>(&ctrl)) == kResultOk);
    VT_CHECK(proc->canProcessSampleSize(kSample32) == kResultTrue);
    VT_CHECK(proc->getLatencySamples() == 0);
    VT_CHECK(ctrl->getParameterCount() == 30);

    // Check 15 presets, ABI flags (kIsList, kIsBypass, kSpeakerMono), strings, and state round-trip.
    ParameterInfo pinfo{};
    VT_CHECK(ctrl->getParameterInfo(0, pinfo) == kResultOk);
    VT_CHECK_MSG(pinfo.stepCount == 14, "Expected 15 presets (stepCount=14), got %d", pinfo.stepCount);
    VT_CHECK_MSG((pinfo.flags & kParamIsList) != 0 && (pinfo.flags & kParamIsReadOnly) == 0,
                 "Preset param must have kIsList (1<<3) and NOT kIsReadOnly (1<<1), flags=0x%x", pinfo.flags);
    ParameterInfo vinfo{};
    VT_CHECK(ctrl->getParameterInfo(1, vinfo) == kResultOk);
    VT_CHECK_MSG((vinfo.flags & kParamIsList) != 0 && (vinfo.flags & kParamIsReadOnly) == 0,
                 "Voice param must have kIsList (1<<3) and NOT kIsReadOnly (1<<1), flags=0x%x", vinfo.flags);
    ParameterInfo byp_info{};
    VT_CHECK(ctrl->getParameterInfo(15, byp_info) == kResultOk);
    VT_CHECK_MSG((byp_info.flags & kParamIsBypass) != 0 && (byp_info.flags & kParamIsProgramChange) == 0,
                 "Bypass param must have kIsBypass (1<<16) and NOT kIsProgramChange (1<<15), flags=0x%x", byp_info.flags);
    ParameterInfo thr_info{};
    VT_CHECK(ctrl->getParameterInfo(7, thr_info) == kResultOk);
    VT_CHECK(thr_info.title[5] == u'T');  // "Perc Thresh"

    // Verify kSpeakerMono (1<<19) accepted and invalid Center speaker (0x4) rejected.
    SpeakerArrangement mono_in = kSpeakerMono;
    SpeakerArrangement stereo_outs[6] = {kSpeakerStereo, kSpeakerStereo, kSpeakerStereo,
                                         kSpeakerStereo, kSpeakerStereo, kSpeakerStereo};
    VT_CHECK(proc->setBusArrangements(&mono_in, 1, stereo_outs, 6) == kResultOk);
    SpeakerArrangement bad_center = 0x4ull;
    VT_CHECK(proc->setBusArrangements(&bad_center, 1, stereo_outs, 6) == kResultFalse);
    SpeakerArrangement stereo_in = kSpeakerStereo;
    VT_CHECK(proc->setBusArrangements(&stereo_in, 1, stereo_outs, 6) == kResultOk);

    // Verify getParamValueByString / getParamStringByValue for preset, voice, and boolean params.
    String128 s128{};
    VT_CHECK(ctrl->getParamStringByValue(0, ctrl->plainParamToNormalized(0, 10.0), s128) == kResultOk);
    std::string p10_str;
    for (int i = 0; i < 128 && s128[i] != u'\0'; ++i) p10_str.push_back(static_cast<char>(s128[i]));
    VT_CHECK_MSG(p10_str == "whisper-tonal", "Expected preset 10 == 'whisper-tonal', got '%s'", p10_str.c_str());
    ParamValue parsed_norm = -1.0;
    VT_CHECK(ctrl->getParamValueByString(0, s128, parsed_norm) == kResultOk);
    VT_CHECK(std::abs(ctrl->normalizedParamToPlain(0, parsed_norm) - 10.0) < 0.01);
    char16_t voice_u16[] = u"Warm Keys";
    VT_CHECK(ctrl->getParamValueByString(1, voice_u16, parsed_norm) == kResultOk);
    VT_CHECK(std::abs(ctrl->normalizedParamToPlain(1, parsed_norm) - 2.0) < 0.01);
    char16_t on_u16[] = u"On";
    VT_CHECK(ctrl->getParamValueByString(15, on_u16, parsed_norm) == kResultOk);
    VT_CHECK(parsed_norm == 1.0);

    // Verify IParameterChanges automation updates parameter during process().
    SingleParamQueue gain_q(2, 0, ctrl->plainParamToNormalized(2, 9.0));
    SingleParamChanges gain_changes(&gain_q);
    ProcessData auto_pd{};
    auto_pd.processMode = kRealtime;
    auto_pd.symbolicSampleSize = kSample32;
    auto_pd.numSamples = 0;
    auto_pd.inputParameterChanges = &gain_changes;
    VT_CHECK(proc->process(auto_pd) == kResultOk);
    VT_CHECK_MSG(std::abs(ctrl->normalizedParamToPlain(2, ctrl->getParamNormalized(2)) - 9.0) < 0.01,
                 "IParameterChanges automation did not update Input Gain to +9 dB");

    const double set_gain = ctrl->plainParamToNormalized(2, 6.0);
    VT_CHECK(ctrl->setParamNormalized(2, set_gain) == kResultOk);
    VT_CHECK(std::abs(ctrl->normalizedParamToPlain(2, ctrl->getParamNormalized(2)) - 6.0) < 0.01);

    const double set_preset = ctrl->plainParamToNormalized(0, 10.0);  // whisper-tonal
    VT_CHECK(ctrl->setParamNormalized(0, set_preset) == kResultOk);

    MemStream state;
    VT_CHECK(comp->getState(&state) == kResultOk);
    VT_CHECK(state.size() > 0);
    VT_CHECK(ctrl->setParamNormalized(2, ctrl->plainParamToNormalized(2, -12.0)) == kResultOk);
    state.rewind();
    VT_CHECK(comp->setState(&state) == kResultOk);
    VT_CHECK(std::abs(ctrl->normalizedParamToPlain(2, ctrl->getParamNormalized(2)) - 6.0) < 0.01);
    VT_CHECK(std::abs(ctrl->normalizedParamToPlain(0, ctrl->getParamNormalized(0)) - 10.0) < 0.01);

    // Reset back to default preset for kick + tonal stem checks.
    VT_CHECK(ctrl->setParamNormalized(0, 0.0) == kResultOk);
    VT_CHECK(ctrl->setParamNormalized(2, ctrl->plainParamToNormalized(2, 0.0)) == kResultOk);
    VT_CHECK(comp->setActive(1) == kResultOk);

    for (double sr : {44100.0, 48000.0, 96000.0}) {
        const size_t n = 4096;
        std::vector<float> sig(n, 0.0f);
        vt_test::add_kick_burst(sig, 128, static_cast<float>(sr), 0.75f);
        for (size_t i = 0; i < n; ++i) {
            if (i >= 2000) sig[i] += 0.35f * std::sin(vt::kTwoPi * 220.0f * static_cast<float>(i) / static_cast<float>(sr));
        }

        // Prefix-invariance check at k=1024
        std::vector<float> sig_alt = sig;
        for (size_t i = 1024; i < n; ++i) sig_alt[i] = -sig_alt[i];

        std::vector<std::vector<float>> mix1, kick1, ton1, mix2, kick2, ton2;
        std::vector<Event> events1;
        render_block_6out(proc, sig, mix1, kick1, ton1, sr, 64, &events1);
        render_block_6out(proc, sig_alt, mix2, kick2, ton2, sr, 64);

        VT_CHECK_MSG(std::memcmp(mix1[0].data(), mix2[0].data(), 1024 * sizeof(float)) == 0,
                     "VST3 prefix invariance violated at %.0f Hz", sr);
        float kick_pk = 0.0f;
        for (float v : kick1[0]) kick_pk = std::max(kick_pk, std::abs(v));
        VT_CHECK_MSG(kick_pk > 0.05f, "VST3 Kick output bus silent at %.0f Hz (pk=%.4f)", sr, kick_pk);
        bool saw_kick_on = false;
        bool saw_kick_off = false;
        for (const auto& ev : events1) {
            if (ev.type == kNoteOnEvent && ev.noteOn.pitch == 36 && ev.noteOn.velocity > 0.0f) saw_kick_on = true;
            if (ev.type == kNoteOffEvent && ev.noteOff.pitch == 36) saw_kick_off = true;
        }
        VT_CHECK_MSG(saw_kick_on, "VST3 MIDI output bus did not emit NoteOn(36) for kick at %.0f Hz", sr);
        VT_CHECK_MSG(saw_kick_off, "VST3 MIDI output bus did not emit NoteOff(36) for kick at %.0f Hz", sr);
        std::printf("  [VST3 %.0f Hz] 6-bus + MIDI out OK, kick_pk=%.3f, events=%zu (on=%d off=%d), prefix-invariant\n",
                    sr, kick_pk, events1.size(), saw_kick_on ? 1 : 0, saw_kick_off ? 1 : 0);
    }

    VT_CHECK(comp->setActive(0) == kResultOk);
    ctrl->release();
    proc->release();
    VT_CHECK(comp->terminate() == kResultOk);
    comp->release();
    factory->release();
    VT_CHECK(exit_fn());
    return vt_test::finish_tests("test_vst3_host");
}
