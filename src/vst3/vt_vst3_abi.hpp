#pragma once
// Declares the minimal zero-dependency MIT-licensed VST 3.7 C++/COM ABI structs, IIDs, and pure-virtual interfaces.

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_WIN32)
  #define VT_VST3_CALL __stdcall
  #define VT_VST3_EXPORT __declspec(dllexport)
#else
  #define VT_VST3_CALL
  #define VT_VST3_EXPORT __attribute__((visibility("default")))
#endif

namespace vt::vst3 {

using tresult = int32_t;
using int32 = int32_t;
using uint32 = uint32_t;
using int64 = int64_t;
using uint64 = uint64_t;
using TBool = uint8_t;
using TChar = char16_t;
using String128 = TChar[128];
using TUID = int8_t[16];
using FIDString = const char*;
using ParamID = uint32;
using ParamValue = double;
using UnitID = int32;
using SampleRate = double;
using SpeakerArrangement = uint64;

#if defined(_WIN32)
inline constexpr tresult kResultOk = 0;
inline constexpr tresult kResultTrue = 0;
inline constexpr tresult kResultFalse = 1;
inline constexpr tresult kNoInterface = static_cast<tresult>(0x80004002u);      // E_NOINTERFACE
inline constexpr tresult kInvalidArgument = static_cast<tresult>(0x80070057u);  // E_INVALIDARG
inline constexpr tresult kNotImplemented = static_cast<tresult>(0x80004001u);   // E_NOTIMPL
inline constexpr tresult kInternalError = static_cast<tresult>(0x80004005u);    // E_FAIL
#else
inline constexpr tresult kResultOk = 0;
inline constexpr tresult kResultTrue = 0;
inline constexpr tresult kResultFalse = 1;
inline constexpr tresult kNoInterface = -1;
inline constexpr tresult kInvalidArgument = 2;
inline constexpr tresult kNotImplemented = 3;
inline constexpr tresult kInternalError = 4;
#endif

inline constexpr int32 kMediaAudio = 0;
inline constexpr int32 kMediaEvent = 1;
inline constexpr int32 kBusInput = 0;
inline constexpr int32 kBusOutput = 1;
inline constexpr int32 kBusMain = 0;
inline constexpr int32 kBusAux = 1;
inline constexpr uint32 kBusDefaultActive = 1u << 0;

inline constexpr int32 kSample32 = 0;
inline constexpr int32 kSample64 = 1;
inline constexpr int32 kRealtime = 0;
inline constexpr int32 kPrefetch = 1;
inline constexpr int32 kOffline = 2;
inline constexpr int32 kSimpleModeSupported = 2;
inline constexpr uint32 kNoTail = 0;

inline constexpr SpeakerArrangement kSpeakerStereo = 0x3ull;         // kSpeakerL | kSpeakerR
inline constexpr SpeakerArrangement kSpeakerMono = 1ull << 19;         // kSpeakerM (0x80000)

inline constexpr int32 kParamCanAutomate = 1 << 0;
inline constexpr int32 kParamIsReadOnly = 1 << 1;
inline constexpr int32 kParamIsList = 1 << 3;
inline constexpr int32 kParamIsProgramChange = 1 << 15;
inline constexpr int32 kParamIsBypass = 1 << 16;

inline constexpr int32 kSeekSet = 0;
inline constexpr int32 kSeekCur = 1;
inline constexpr int32 kSeekEnd = 2;

inline constexpr int32 kClassManyInstances = 0x7FFFFFFF;
inline constexpr int32 kFactoryUnicode = 0x10;

struct TUIDWrap {
    TUID bytes;
};

#if defined(_WIN32)
constexpr TUIDWrap make_uid(uint32 l1, uint32 l2, uint32 l3, uint32 l4) noexcept {
    return {{
        static_cast<int8_t>(l1 & 0xFFu),
        static_cast<int8_t>((l1 >> 8) & 0xFFu),
        static_cast<int8_t>((l1 >> 16) & 0xFFu),
        static_cast<int8_t>((l1 >> 24) & 0xFFu),
        static_cast<int8_t>((l2 >> 16) & 0xFFu),
        static_cast<int8_t>((l2 >> 24) & 0xFFu),
        static_cast<int8_t>(l2 & 0xFFu),
        static_cast<int8_t>((l2 >> 8) & 0xFFu),
        static_cast<int8_t>((l3 >> 24) & 0xFFu),
        static_cast<int8_t>((l3 >> 16) & 0xFFu),
        static_cast<int8_t>((l3 >> 8) & 0xFFu),
        static_cast<int8_t>(l3 & 0xFFu),
        static_cast<int8_t>((l4 >> 24) & 0xFFu),
        static_cast<int8_t>((l4 >> 16) & 0xFFu),
        static_cast<int8_t>((l4 >> 8) & 0xFFu),
        static_cast<int8_t>(l4 & 0xFFu),
    }};
}
#else
constexpr TUIDWrap make_uid(uint32 l1, uint32 l2, uint32 l3, uint32 l4) noexcept {
    return {{
        static_cast<int8_t>((l1 >> 24) & 0xFFu),
        static_cast<int8_t>((l1 >> 16) & 0xFFu),
        static_cast<int8_t>((l1 >> 8) & 0xFFu),
        static_cast<int8_t>(l1 & 0xFFu),
        static_cast<int8_t>((l2 >> 24) & 0xFFu),
        static_cast<int8_t>((l2 >> 16) & 0xFFu),
        static_cast<int8_t>((l2 >> 8) & 0xFFu),
        static_cast<int8_t>(l2 & 0xFFu),
        static_cast<int8_t>((l3 >> 24) & 0xFFu),
        static_cast<int8_t>((l3 >> 16) & 0xFFu),
        static_cast<int8_t>((l3 >> 8) & 0xFFu),
        static_cast<int8_t>(l3 & 0xFFu),
        static_cast<int8_t>((l4 >> 24) & 0xFFu),
        static_cast<int8_t>((l4 >> 16) & 0xFFu),
        static_cast<int8_t>((l4 >> 8) & 0xFFu),
        static_cast<int8_t>(l4 & 0xFFu),
    }};
}
#endif

inline bool uid_equal(const void* a, const TUID& b) noexcept {
    return a != nullptr && std::memcmp(a, b, 16) == 0;
}

inline constexpr TUIDWrap kIidFUnknown = make_uid(0x00000000u, 0x00000000u, 0xC0000000u, 0x00000046u);
inline constexpr TUIDWrap kIidIPluginFactory = make_uid(0x7A4D811Cu, 0x52114A1Fu, 0xAED9D2EEu, 0x0B43BF9Fu);
inline constexpr TUIDWrap kIidIPluginFactory2 = make_uid(0x0007B650u, 0xF24B4C0Bu, 0xA464EDB9u, 0xF00B2ABBu);
inline constexpr TUIDWrap kIidIPluginBase = make_uid(0x22888DDBu, 0x156E45AEu, 0x8358B348u, 0x08190625u);
inline constexpr TUIDWrap kIidIComponent = make_uid(0xE831FF31u, 0xF2D54301u, 0x928EBBEEu, 0x25697802u);
inline constexpr TUIDWrap kIidIAudioProcessor = make_uid(0x42043F99u, 0xB7DA453Cu, 0xA569E79Du, 0x9AAEC33Du);
inline constexpr TUIDWrap kIidIEditController = make_uid(0xDCD7BBE3u, 0x7742448Du, 0xA874AACCu, 0x979C759Eu);
inline constexpr TUIDWrap kIidIBStream = make_uid(0xC3BF6EA2u, 0x30994752u, 0x9B6BF990u, 0x1EE33E9Bu);
inline constexpr TUIDWrap kIidIParamValueQueue = make_uid(0x01263A18u, 0xED074F6Fu, 0x98C9D356u, 0x4686F9BAu);
inline constexpr TUIDWrap kIidIParameterChanges = make_uid(0xA4779663u, 0x0BB64A56u, 0xB44384A8u, 0x466FEB9Du);
inline constexpr TUIDWrap kIidIEventList = make_uid(0x3A2C4214u, 0x346349FEu, 0xB2C4F397u, 0xB9695A44u);

using int16 = int16_t;
using uint16 = uint16_t;
using uint8 = uint8_t;

inline constexpr uint16 kEventIsLive = 1u << 0;
inline constexpr uint16 kNoteOnEvent = 0u;
inline constexpr uint16 kNoteOffEvent = 1u;

struct NoteOnEvent {
    int16 channel;
    int16 pitch;
    float tuning;
    float velocity;
    int32 length;
    int32 noteId;
};

struct NoteOffEvent {
    int16 channel;
    int16 pitch;
    float velocity;
    int32 noteId;
    float tuning;
};

struct DataEvent {
    uint32 size;
    uint32 type;
    const uint8* bytes;
};

struct Event {
    int32 busIndex;
    int32 sampleOffset;
    double ppqPosition;
    uint16 flags;
    uint16 type;
    union {
        NoteOnEvent noteOn;
        NoteOffEvent noteOff;
        DataEvent data;
    };
};

// Unique class ID for Voice Transducer VST3 (SingleComponentEffect).
inline constexpr TUIDWrap kVtComponentCid = make_uid(0x56545244u, 0x436C4275u, 0x9F21A0E4u, 0x31000001u);

struct PFactoryInfo {
    char vendor[64];
    char url[256];
    char email[128];
    int32 flags;
};

struct PClassInfo {
    TUID cid;
    int32 cardinality;
    char category[32];
    char name[64];
};

struct PClassInfo2 {
    TUID cid;
    int32 cardinality;
    char category[32];
    char name[64];
    uint32 classFlags;
    char subCategories[128];
    char vendor[64];
    char version[64];
    char sdkVersion[64];
};

struct BusInfo {
    int32 mediaType;
    int32 direction;
    int32 channelCount;
    String128 name;
    int32 busType;
    uint32 flags;
};

struct RoutingInfo {
    int32 mediaType;
    int32 busIndex;
    int32 channel;
};

struct ProcessSetup {
    int32 processMode;
    int32 symbolicSampleSize;
    int32 maxSamplesPerBlock;
    SampleRate sampleRate;
};

struct AudioBusBuffers {
    int32 numChannels;
    uint64 silenceFlags;
    union {
        float** channelBuffers32;
        double** channelBuffers64;
    };
};

struct ParameterInfo {
    ParamID id;
    String128 title;
    String128 shortTitle;
    String128 units;
    int32 stepCount;
    ParamValue defaultNormalizedValue;
    UnitID unitId;
    int32 flags;
};

class FUnknown {
public:
    virtual tresult VT_VST3_CALL queryInterface(const TUID _iid, void** obj) = 0;
    virtual uint32 VT_VST3_CALL addRef() = 0;
    virtual uint32 VT_VST3_CALL release() = 0;
};

class IBStream : public FUnknown {
public:
    virtual tresult VT_VST3_CALL read(void* buffer, int32 numBytes, int32* numBytesRead) = 0;
    virtual tresult VT_VST3_CALL write(void* buffer, int32 numBytes, int32* numBytesWritten) = 0;
    virtual tresult VT_VST3_CALL seek(int64 pos, int32 mode, int64* result) = 0;
    virtual tresult VT_VST3_CALL tell(int64* pos) = 0;
};

class IParamValueQueue : public FUnknown {
public:
    virtual ParamID VT_VST3_CALL getParameterId() = 0;
    virtual int32 VT_VST3_CALL getPointCount() = 0;
    virtual tresult VT_VST3_CALL getPoint(int32 index, int32& sampleOffset, ParamValue& value) = 0;
    virtual tresult VT_VST3_CALL addPoint(int32 sampleOffset, ParamValue value, int32& index) = 0;
};

class IParameterChanges : public FUnknown {
public:
    virtual int32 VT_VST3_CALL getParameterCount() = 0;
    virtual IParamValueQueue* VT_VST3_CALL getParameterData(int32 index) = 0;
    virtual IParamValueQueue* VT_VST3_CALL addParameterData(const ParamID& id, int32& index) = 0;
};

class IEventList : public FUnknown {
public:
    virtual int32 VT_VST3_CALL getEventCount() = 0;
    virtual tresult VT_VST3_CALL getEvent(int32 index, Event& e) = 0;
    virtual tresult VT_VST3_CALL addEvent(Event& e) = 0;
};

struct ProcessData {
    int32 processMode;
    int32 symbolicSampleSize;
    int32 numSamples;
    int32 numInputs;
    int32 numOutputs;
    AudioBusBuffers* inputs;
    AudioBusBuffers* outputs;
    IParameterChanges* inputParameterChanges;
    IParameterChanges* outputParameterChanges;
    IEventList* inputEvents;
    IEventList* outputEvents;
    void* processContext;
};

class IPluginBase : public FUnknown {
public:
    virtual tresult VT_VST3_CALL initialize(FUnknown* context) = 0;
    virtual tresult VT_VST3_CALL terminate() = 0;
};

class IComponent : public IPluginBase {
public:
    virtual tresult VT_VST3_CALL getControllerClassId(TUID classId) = 0;
    virtual tresult VT_VST3_CALL setIoMode(int32 mode) = 0;
    virtual int32 VT_VST3_CALL getBusCount(int32 type, int32 dir) = 0;
    virtual tresult VT_VST3_CALL getBusInfo(int32 type, int32 dir, int32 index, BusInfo& bus) = 0;
    virtual tresult VT_VST3_CALL getRoutingInfo(RoutingInfo& inInfo, RoutingInfo& outInfo) = 0;
    virtual tresult VT_VST3_CALL activateBus(int32 type, int32 dir, int32 index, TBool state) = 0;
    virtual tresult VT_VST3_CALL setActive(TBool state) = 0;
    virtual tresult VT_VST3_CALL setState(IBStream* state) = 0;
    virtual tresult VT_VST3_CALL getState(IBStream* state) = 0;
};

class IAudioProcessor : public FUnknown {
public:
    virtual tresult VT_VST3_CALL setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
                                                    SpeakerArrangement* outputs, int32 numOuts) = 0;
    virtual tresult VT_VST3_CALL getBusArrangement(int32 dir, int32 index, SpeakerArrangement& arr) = 0;
    virtual tresult VT_VST3_CALL canProcessSampleSize(int32 symbolicSampleSize) = 0;
    virtual uint32 VT_VST3_CALL getLatencySamples() = 0;
    virtual tresult VT_VST3_CALL setupProcessing(ProcessSetup& setup) = 0;
    virtual tresult VT_VST3_CALL setProcessing(TBool state) = 0;
    virtual tresult VT_VST3_CALL process(ProcessData& data) = 0;
    virtual uint32 VT_VST3_CALL getTailSamples() = 0;
};

class IEditController : public IPluginBase {
public:
    virtual tresult VT_VST3_CALL setComponentState(IBStream* state) = 0;
    virtual tresult VT_VST3_CALL setState(IBStream* state) = 0;
    virtual tresult VT_VST3_CALL getState(IBStream* state) = 0;
    virtual int32 VT_VST3_CALL getParameterCount() = 0;
    virtual tresult VT_VST3_CALL getParameterInfo(int32 paramIndex, ParameterInfo& info) = 0;
    virtual tresult VT_VST3_CALL getParamStringByValue(ParamID id, ParamValue valueNormalized, String128 string) = 0;
    virtual tresult VT_VST3_CALL getParamValueByString(ParamID id, TChar* string, ParamValue& valueNormalized) = 0;
    virtual ParamValue VT_VST3_CALL normalizedParamToPlain(ParamID id, ParamValue valueNormalized) = 0;
    virtual ParamValue VT_VST3_CALL plainParamToNormalized(ParamID id, ParamValue plainValue) = 0;
    virtual ParamValue VT_VST3_CALL getParamNormalized(ParamID id) = 0;
    virtual tresult VT_VST3_CALL setParamNormalized(ParamID id, ParamValue value) = 0;
    virtual tresult VT_VST3_CALL setComponentHandler(FUnknown* handler) = 0;
    virtual FUnknown* VT_VST3_CALL createView(FIDString name) = 0;
};

class IPluginFactory : public FUnknown {
public:
    virtual tresult VT_VST3_CALL getFactoryInfo(PFactoryInfo* info) = 0;
    virtual int32 VT_VST3_CALL countClasses() = 0;
    virtual tresult VT_VST3_CALL getClassInfo(int32 index, PClassInfo* info) = 0;
    virtual tresult VT_VST3_CALL createInstance(FIDString cid, FIDString _iid, void** obj) = 0;
};

class IPluginFactory2 : public IPluginFactory {
public:
    virtual tresult VT_VST3_CALL getClassInfo2(int32 index, PClassInfo2* info) = 0;
};

static_assert(sizeof(TUID) == 16, "TUID must be 16 bytes");
static_assert(sizeof(String128) == 256, "String128 must be 256 bytes");
static_assert(sizeof(void*) != 8 || sizeof(Event) == 48, "VST3 64-bit Event must be 48 bytes");
static_assert(sizeof(void*) != 8 || offsetof(Event, noteOn) == 24, "VST3 64-bit Event.noteOn offset must be 24");

}  // namespace vt::vst3
