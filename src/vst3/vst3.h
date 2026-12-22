// The part of the VST3 plug-in interface that PlainEQ needs, declared from the published
// interface (Steinberg pluginterfaces, MIT license). Names follow the original.
// VST is a registered trademark of Steinberg Media Technologies GmbH.
#pragma once

#include <guiddef.h>

#include <cstdint>
#include <cstring>

namespace vst {

using int32 = int32_t;
using uint32 = uint32_t;
using int64 = int64_t;
using uint64 = uint64_t;
using tresult = int32;
using TUID = char[16];
using FIDString = const char*;
using char16 = wchar_t;
using String128 = char16[128];
using ParamID = uint32;
using ParamValue = double;
using TBool = uint8_t;
using SpeakerArrangement = uint64;

enum : tresult {
    kResultOk = 0,
    kResultTrue = 0,
    kResultFalse = 1,
    kNoInterface = static_cast<tresult>(0x80004002),
    kInvalidArgument = static_cast<tresult>(0x80070057),
    kNotImplemented = static_cast<tresult>(0x80004001),
};

// IIDs are written as four 32-bit words in the original; on Windows they are laid out like a GUID.
constexpr GUID uid(uint32 a, uint32 b, uint32 c, uint32 d) {
    return {a, static_cast<unsigned short>(b >> 16), static_cast<unsigned short>(b),
            {static_cast<unsigned char>(c >> 24), static_cast<unsigned char>(c >> 16), static_cast<unsigned char>(c >> 8), static_cast<unsigned char>(c),
             static_cast<unsigned char>(d >> 24), static_cast<unsigned char>(d >> 16), static_cast<unsigned char>(d >> 8), static_cast<unsigned char>(d)}};
}
inline bool same(const char* id, const GUID& g) { return memcmp(id, &g, 16) == 0; }

struct FUnknown {
    static constexpr GUID iid = uid(0x00000000, 0x00000000, 0xC0000000, 0x00000046);
    virtual tresult __stdcall queryInterface(const TUID id, void** object) = 0;
    virtual uint32 __stdcall addRef() = 0;
    virtual uint32 __stdcall release() = 0;
};

struct IBStream : FUnknown {
    static constexpr GUID iid = uid(0xC3BF6EA2, 0x30994752, 0x9B6BF990, 0x1EE33E9B);
    virtual tresult __stdcall read(void* buffer, int32 bytes, int32* done = nullptr) = 0;
    virtual tresult __stdcall write(void* buffer, int32 bytes, int32* done = nullptr) = 0;
    virtual tresult __stdcall seek(int64 pos, int32 mode, int64* result = nullptr) = 0;
    virtual tresult __stdcall tell(int64* pos) = 0;
};

struct IPluginBase : FUnknown {
    static constexpr GUID iid = uid(0x22888DDB, 0x156E45AE, 0x8358B348, 0x08190625);
    virtual tresult __stdcall initialize(FUnknown* context) = 0;
    virtual tresult __stdcall terminate() = 0;
};

struct PFactoryInfo {
    enum { kUnicode = 1 << 4 };
    char vendor[64], url[256], email[128];
    int32 flags;
};
struct PClassInfo {
    enum { kManyInstances = 0x7FFFFFFF };
    TUID cid;
    int32 cardinality;
    char category[32], name[64];
};
struct PClassInfo2 {
    TUID cid;
    int32 cardinality;
    char category[32], name[64];
    uint32 classFlags;
    char subCategories[128], vendor[64], version[64], sdkVersion[64];
};
struct PClassInfoW {
    TUID cid;
    int32 cardinality;
    char category[32];
    char16 name[64];
    uint32 classFlags;
    char subCategories[128];
    char16 vendor[64], version[64], sdkVersion[64];
};
struct IPluginFactory : FUnknown {
    static constexpr GUID iid = uid(0x7A4D811C, 0x52114A1F, 0xAED9D2EE, 0x0B43BF9F);
    virtual tresult __stdcall getFactoryInfo(PFactoryInfo* info) = 0;
    virtual int32 __stdcall countClasses() = 0;
    virtual tresult __stdcall getClassInfo(int32 index, PClassInfo* info) = 0;
    virtual tresult __stdcall createInstance(FIDString cid, FIDString id, void** object) = 0;
};
struct IPluginFactory2 : IPluginFactory {
    static constexpr GUID iid = uid(0x0007B650, 0xF24B4C0B, 0xA464EDB9, 0xF00B2ABB);
    virtual tresult __stdcall getClassInfo2(int32 index, PClassInfo2* info) = 0;
};
struct IPluginFactory3 : IPluginFactory2 {
    static constexpr GUID iid = uid(0x4555A2AB, 0xC1234E57, 0x9B122910, 0x36878931);
    virtual tresult __stdcall getClassInfoUnicode(int32 index, PClassInfoW* info) = 0;
    virtual tresult __stdcall setHostContext(FUnknown* context) = 0;
};

enum MediaTypes { kAudio = 0, kEvent = 1 };
enum BusDirections { kInput = 0, kOutput = 1 };
struct BusInfo {
    enum { kMain = 0, kDefaultActive = 1 };
    int32 mediaType, direction, channelCount;
    String128 name;
    int32 busType;
    uint32 flags;
};
struct RoutingInfo { int32 mediaType, busIndex, channel; };

struct IComponent : IPluginBase {
    static constexpr GUID iid = uid(0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802);
    virtual tresult __stdcall getControllerClassId(TUID classId) = 0;
    virtual tresult __stdcall setIoMode(int32 mode) = 0;
    virtual int32 __stdcall getBusCount(int32 type, int32 dir) = 0;
    virtual tresult __stdcall getBusInfo(int32 type, int32 dir, int32 index, BusInfo& bus) = 0;
    virtual tresult __stdcall getRoutingInfo(RoutingInfo& in, RoutingInfo& out) = 0;
    virtual tresult __stdcall activateBus(int32 type, int32 dir, int32 index, TBool state) = 0;
    virtual tresult __stdcall setActive(TBool state) = 0;
    virtual tresult __stdcall setState(IBStream* state) = 0;
    virtual tresult __stdcall getState(IBStream* state) = 0;
};

enum SymbolicSampleSizes { kSample32 = 0, kSample64 = 1 };
struct ProcessSetup {
    int32 processMode, symbolicSampleSize, maxSamplesPerBlock;
    double sampleRate;
};
struct AudioBusBuffers {
    int32 numChannels;
    uint64 silenceFlags;
    union { float** channelBuffers32; double** channelBuffers64; };
};
struct IParamValueQueue : FUnknown {
    static constexpr GUID iid = uid(0x01263A18, 0xED074F6F, 0x98C9D356, 0x4686F9BA);
    virtual ParamID __stdcall getParameterId() = 0;
    virtual int32 __stdcall getPointCount() = 0;
    virtual tresult __stdcall getPoint(int32 index, int32& sampleOffset, ParamValue& value) = 0;
    virtual tresult __stdcall addPoint(int32 sampleOffset, ParamValue value, int32& index) = 0;
};
struct IParameterChanges : FUnknown {
    static constexpr GUID iid = uid(0xA4779663, 0x0BB64A56, 0xB44384A8, 0x466FEB9D);
    virtual int32 __stdcall getParameterCount() = 0;
    virtual IParamValueQueue* __stdcall getParameterData(int32 index) = 0;
    virtual IParamValueQueue* __stdcall addParameterData(const ParamID& id, int32& index) = 0;
};
struct ProcessData {
    int32 processMode, symbolicSampleSize, numSamples, numInputs, numOutputs;
    AudioBusBuffers *inputs, *outputs;
    IParameterChanges *inputParameterChanges, *outputParameterChanges;
    void *inputEvents, *outputEvents, *processContext;
};
struct IAudioProcessor : FUnknown {
    static constexpr GUID iid = uid(0x42043F99, 0xB7DA453C, 0xA569E79D, 0x9AAEC33D);
    virtual tresult __stdcall setBusArrangements(SpeakerArrangement* in, int32 numIns, SpeakerArrangement* out, int32 numOuts) = 0;
    virtual tresult __stdcall getBusArrangement(int32 dir, int32 index, SpeakerArrangement& arr) = 0;
    virtual tresult __stdcall canProcessSampleSize(int32 size) = 0;
    virtual uint32 __stdcall getLatencySamples() = 0;
    virtual tresult __stdcall setupProcessing(ProcessSetup& setup) = 0;
    virtual tresult __stdcall setProcessing(TBool state) = 0;
    virtual tresult __stdcall process(ProcessData& data) = 0;
    virtual uint32 __stdcall getTailSamples() = 0;
};
struct IProcessContextRequirements : FUnknown {
    static constexpr GUID iid = uid(0x2A654303, 0xEF764E3D, 0x95B5FE83, 0x730EF6D0);
    virtual uint32 __stdcall getProcessContextRequirements() = 0;
};

struct ViewRect { int32 left, top, right, bottom; };
struct IPlugFrame;
struct IPlugView : FUnknown {
    static constexpr GUID iid = uid(0x5BC32507, 0xD06049EA, 0xA6151B52, 0x2B755B29);
    virtual tresult __stdcall isPlatformTypeSupported(FIDString type) = 0;
    virtual tresult __stdcall attached(void* parent, FIDString type) = 0;
    virtual tresult __stdcall removed() = 0;
    virtual tresult __stdcall onWheel(float distance) = 0;
    virtual tresult __stdcall onKeyDown(char16 key, int16_t code, int16_t modifiers) = 0;
    virtual tresult __stdcall onKeyUp(char16 key, int16_t code, int16_t modifiers) = 0;
    virtual tresult __stdcall getSize(ViewRect* size) = 0;
    virtual tresult __stdcall onSize(ViewRect* size) = 0;
    virtual tresult __stdcall onFocus(TBool state) = 0;
    virtual tresult __stdcall setFrame(IPlugFrame* frame) = 0;
    virtual tresult __stdcall canResize() = 0;
    virtual tresult __stdcall checkSizeConstraint(ViewRect* rect) = 0;
};
struct IPlugFrame : FUnknown {
    static constexpr GUID iid = uid(0x367FAF01, 0xAFA94693, 0x8D4DA2A0, 0xED0882A3);
    virtual tresult __stdcall resizeView(IPlugView* view, ViewRect* size) = 0;
};
struct IPlugViewContentScaleSupport : FUnknown {
    static constexpr GUID iid = uid(0x65ED9690, 0x8AC44525, 0x8AADEF7A, 0x72EA703F);
    virtual tresult __stdcall setContentScaleFactor(float factor) = 0;
};

struct ParameterInfo {
    enum { kCanAutomate = 1 << 0, kIsReadOnly = 1 << 1, kIsList = 1 << 3, kIsHidden = 1 << 4, kIsBypass = 1 << 16 };
    ParamID id;
    String128 title, shortTitle, units;
    int32 stepCount;
    ParamValue defaultNormalizedValue;
    int32 unitId, flags;
};
static_assert(sizeof(ParameterInfo) == 792 && sizeof(BusInfo) == 276 && sizeof(ProcessSetup) == 24 && sizeof(AudioBusBuffers) == 24 && sizeof(ProcessData) == 80);

struct IComponentHandler : FUnknown {
    static constexpr GUID iid = uid(0x93A0BEA3, 0x0BD045DB, 0x8E890B0C, 0xC1E46AC6);
    virtual tresult __stdcall beginEdit(ParamID id) = 0;
    virtual tresult __stdcall performEdit(ParamID id, ParamValue value) = 0;
    virtual tresult __stdcall endEdit(ParamID id) = 0;
    virtual tresult __stdcall restartComponent(int32 flags) = 0;
};
struct IEditController : IPluginBase {
    static constexpr GUID iid = uid(0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E);
    virtual tresult __stdcall setComponentState(IBStream* state) = 0;
    virtual tresult __stdcall setState(IBStream* state) = 0;
    virtual tresult __stdcall getState(IBStream* state) = 0;
    virtual int32 __stdcall getParameterCount() = 0;
    virtual tresult __stdcall getParameterInfo(int32 index, ParameterInfo& info) = 0;
    virtual tresult __stdcall getParamStringByValue(ParamID id, ParamValue value, String128 string) = 0;
    virtual tresult __stdcall getParamValueByString(ParamID id, char16* string, ParamValue& value) = 0;
    virtual ParamValue __stdcall normalizedParamToPlain(ParamID id, ParamValue value) = 0;
    virtual ParamValue __stdcall plainParamToNormalized(ParamID id, ParamValue value) = 0;
    virtual ParamValue __stdcall getParamNormalized(ParamID id) = 0;
    virtual tresult __stdcall setParamNormalized(ParamID id, ParamValue value) = 0;
    virtual tresult __stdcall setComponentHandler(IComponentHandler* handler) = 0;
    virtual IPlugView* __stdcall createView(FIDString name) = 0;
};

}  // namespace vst
