// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "CodeGenContext.h"

#include "CodeGenA64.h"
#include "CodeGenLower.h"
#include "CodeGenX64.h"

#include "Luau/CodeGenCommon.h"
#include "Luau/CodeBlockUnwind.h"
#include "Luau/UnwindBuilder.h"
#include "Luau/UnwindBuilderDwarf2.h"
#include "Luau/UnwindBuilderWin.h"
#include "Luau/StringUtils.h"

#include "lapi.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "ltable.h"

#include <algorithm>

#include <stdio.h>

LUAU_FASTINTVARIABLE(LuauCodeGenBlockSize, 4 * 1024 * 1024)
LUAU_FASTINTVARIABLE(LuauCodeGenMaxTotalSize, 256 * 1024 * 1024)
LUAU_FASTFLAGVARIABLE(LuauCodegenRuntimeFeedback)
LUAU_FASTFLAGVARIABLE(LuauCodegenPromoExtras)

namespace Luau
{
namespace CodeGen
{

// PCG32 PRNG helpers for JIT layout randomization.
// Uses the same algorithm and constants as the Lua VM (lmathlib.cpp) for consistency.
uint64_t jitRngSeed(uintptr_t ptr)
{
    uint64_t state = 0;
    state = state * 6364136223846793005ULL + (105 | 1);
    state += uint64_t(ptr);
    state = state * 6364136223846793005ULL + (105 | 1);
    return state;
}

uint32_t jitRngRandom(uint64_t& state)
{
    uint64_t oldstate = state;
    state = oldstate * 6364136223846793005ULL + (105 | 1);
    uint32_t xorshifted = uint32_t(((oldstate >> 18u) ^ oldstate) >> 27u);
    uint32_t rot = uint32_t(oldstate >> 59u);
    return (xorshifted >> rot) | (xorshifted << ((-int32_t(rot)) & 31));
}


static const Instruction kCodeEntryInsn = LOP_NATIVECALL;

// TODO: could be promoted to flags or compilation option fields

// Number of counter hits after which the function might be rebuilt
constexpr uint32_t kRebuildCounterHits = 10'000;

// Number of counter hits after which the recorded register information is considered to be reliable
constexpr uint32_t kReliableFeedbackHits = 2'000;

// Maximum number of times a single function can be rebuilt
constexpr uint32_t kMaxFunctionRebuilds = 5;

// Number of VM hits after which we will natively compile if promoteVmFunctions is enabled
constexpr uint32_t kNativeCompilationHitThreshold = 20'000;

// From CodeGen.cpp
static void* gPerfLogContext = nullptr;
static PerfLogFn gPerfLogFn = nullptr;

unsigned int getCpuFeaturesA64();
unsigned int getCpuFeaturesX64();

void setPerfLog(void* context, PerfLogFn logFn)
{
    gPerfLogContext = context;
    gPerfLogFn = logFn;
}

static void logPerfFunction(Proto* p, uintptr_t addr, unsigned size)
{
    CODEGEN_ASSERT(p->source);

    const char* source = getstr(p->source);
    source = (source[0] == '=' || source[0] == '@') ? source + 1 : "[string]";

    char name[256];
    snprintf(name, sizeof(name), "<luau> %s:%d %s", source, p->linedefined, p->debugname ? getstr(p->debugname) : "");

    if (gPerfLogFn)
        gPerfLogFn(gPerfLogContext, addr, size, name);
}

static void logPerfFunctions(
    const std::vector<Proto*>& moduleProtos,
    const uint8_t* nativeModuleBaseAddress,
    const std::vector<NativeProtoExecDataPtr>& nativeProtos
)
{
    if (gPerfLogFn == nullptr)
        return;

    if (nativeProtos.size() > 0)
        gPerfLogFn(
            gPerfLogContext,
            uintptr_t(nativeModuleBaseAddress),
            unsigned(getNativeProtoExecDataHeader(nativeProtos[0].get()).entryOffsetOrAddress - nativeModuleBaseAddress),
            "<luau helpers>"
        );

    auto protoIt = moduleProtos.begin();

    for (const NativeProtoExecDataPtr& nativeProto : nativeProtos)
    {
        const NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(nativeProto.get());

        while (protoIt != moduleProtos.end() && uint32_t((**protoIt).bytecodeid) != header.bytecodeId)
        {
            ++protoIt;
        }

        CODEGEN_ASSERT(protoIt != moduleProtos.end());

        logPerfFunction(*protoIt, uintptr_t(header.entryOffsetOrAddress), uint32_t(header.nativeCodeSize));

        if (FFlag::LuauCodegenRuntimeFeedback)
            ++protoIt;
    }
}

// If Release is true, the native proto will be removed from the vector and
// ownership will be assigned to the Proto object (for use with the
// StandaloneCodeContext).  If Release is false, the native proto will not be
// removed from the vector (for use with the SharedCodeContext).
template<bool Release, typename NativeProtosVector>
[[nodiscard]] static uint32_t bindNativeProtos(const std::vector<Proto*>& moduleProtos, NativeProtosVector& nativeProtos)
{
    uint32_t protosBound = 0;

    auto protoIt = moduleProtos.begin();

    for (auto& nativeProto : nativeProtos)
    {
        const NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(nativeProto.get());

        while (protoIt != moduleProtos.end() && uint32_t((**protoIt).bytecodeid) != header.bytecodeId)
        {
            ++protoIt;
        }

        CODEGEN_ASSERT(protoIt != moduleProtos.end());

        // The NativeProtoExecData is now owned by the VM and will be destroyed
        // via onDestroyFunction.
        Proto* proto = *protoIt;

        if constexpr (Release)
        {
            proto->execdata = nativeProto.release();
        }
        else
        {
            proto->execdata = nativeProto.get();
        }

        proto->exectarget = reinterpret_cast<uintptr_t>(header.entryOffsetOrAddress);
        proto->codeentry = &kCodeEntryInsn;

        ++protosBound;

        if (FFlag::LuauCodegenRuntimeFeedback)
            ++protoIt;
    }

    return protosBound;
}

BaseCodeGenContext::BaseCodeGenContext(size_t blockSize, size_t maxTotalSize, AllocationCallback* allocationCallback, void* allocationCallbackContext)
    : codeAllocator{blockSize, maxTotalSize, allocationCallback, allocationCallbackContext}
{
    CODEGEN_ASSERT(isSupported());

#if defined(_WIN32)
    unwindBuilder = std::make_unique<UnwindBuilderWin>();
#else
    unwindBuilder = std::make_unique<UnwindBuilderDwarf2>();
#endif

    codeAllocator.context = unwindBuilder.get();
    codeAllocator.createBlockUnwindInfo = createBlockUnwindInfo;
    codeAllocator.destroyBlockUnwindInfo = destroyBlockUnwindInfo;

    initFunctions(context);
}

BaseCodeGenContext::~BaseCodeGenContext()
{
    codeAllocator.deallocate(gateAllocationData);
}

[[nodiscard]] bool BaseCodeGenContext::initHeaderFunctions()
{
#if defined(CODEGEN_TARGET_X64)
    if (!X64::initHeaderFunctions(*this))
        return false;
#elif defined(CODEGEN_TARGET_A64)
    if (!A64::initHeaderFunctions(*this))
        return false;
#endif

    if (gPerfLogFn)
        gPerfLogFn(gPerfLogContext, uintptr_t(context.gateEntry), 4096, "<luau gate>");

    return true;
}


StandaloneCodeGenContext::StandaloneCodeGenContext(
    size_t blockSize,
    size_t maxTotalSize,
    AllocationCallback* allocationCallback,
    void* allocationCallbackContext
)
    : BaseCodeGenContext{blockSize, maxTotalSize, allocationCallback, allocationCallbackContext}
    , sharedAllocator{&codeAllocator}
{
}

[[nodiscard]] std::optional<ModuleBindResult> StandaloneCodeGenContext::tryBindExistingModule(const ModuleId&, const std::vector<Proto*>&)
{
    // The StandaloneCodeGenContext does not support sharing of native code
    return {};
}

[[nodiscard]] ModuleBindResult StandaloneCodeGenContext::bindModule(
    const std::optional<ModuleId>&,
    const std::vector<Proto*>& moduleProtos,
    std::vector<NativeProtoExecDataPtr> nativeProtos,
    const uint8_t* data,
    size_t dataSize,
    const uint8_t* code,
    size_t codeSize
)
{
    NativeModuleRef moduleRef = sharedAllocator.insertAnonymousNativeModule(std::move(nativeProtos), data, dataSize, code, codeSize);

    // If we did not get a NativeModule back, allocation failed:
    if (moduleRef.empty())
        return {CodeGenCompilationResult::AllocationFailed};

    logPerfFunctions(moduleProtos, moduleRef->getModuleBaseAddress(), moduleRef->getNativeProtos());

    // Bind the native protos and acquire an owning reference for each:
    const uint32_t protosBound = bindNativeProtos<false>(moduleProtos, moduleRef->getNativeProtos());
    moduleRef->addRefs(protosBound);

    return {CodeGenCompilationResult::Success, protosBound};
}

VmCodeGenData& StandaloneCodeGenContext::getVmData(lua_State* L)
{
    return vmData;
}

void StandaloneCodeGenContext::onCloseState(lua_State* L) noexcept
{
    // The StandaloneCodeGenContext is owned by the one VM that owns it, so when
    // that VM is destroyed, we destroy *this as well:
    delete this;
}

void StandaloneCodeGenContext::onDestroyFunction(void* execdata) noexcept
{
    getNativeProtoExecDataHeader(static_cast<const uint32_t*>(execdata)).nativeModule->release();
}


SharedCodeGenContext::SharedCodeGenContext(
    size_t blockSize,
    size_t maxTotalSize,
    AllocationCallback* allocationCallback,
    void* allocationCallbackContext
)
    : BaseCodeGenContext{blockSize, maxTotalSize, allocationCallback, allocationCallbackContext}
    , sharedAllocator{&codeAllocator}
{
}

[[nodiscard]] std::optional<ModuleBindResult> SharedCodeGenContext::tryBindExistingModule(
    const ModuleId& moduleId,
    const std::vector<Proto*>& moduleProtos
)
{
    NativeModuleRef nativeModule = sharedAllocator.tryGetNativeModule(moduleId);
    if (nativeModule.empty())
    {
        return {};
    }

    // Bind the native protos and acquire an owning reference for each:
    const uint32_t protosBound = bindNativeProtos<false>(moduleProtos, nativeModule->getNativeProtos());
    nativeModule->addRefs(protosBound);

    return {{CodeGenCompilationResult::Success, protosBound}};
}

[[nodiscard]] ModuleBindResult SharedCodeGenContext::bindModule(
    const std::optional<ModuleId>& moduleId,
    const std::vector<Proto*>& moduleProtos,
    std::vector<NativeProtoExecDataPtr> nativeProtos,
    const uint8_t* data,
    size_t dataSize,
    const uint8_t* code,
    size_t codeSize
)
{
    const std::pair<NativeModuleRef, bool> insertionResult = [&]() -> std::pair<NativeModuleRef, bool>
    {
        if (moduleId.has_value())
        {
            return sharedAllocator.getOrInsertNativeModule(*moduleId, std::move(nativeProtos), data, dataSize, code, codeSize);
        }
        else
        {
            return {sharedAllocator.insertAnonymousNativeModule(std::move(nativeProtos), data, dataSize, code, codeSize), true};
        }
    }();

    // If we did not get a NativeModule back, allocation failed:
    if (insertionResult.first.empty())
        return {CodeGenCompilationResult::AllocationFailed};

    // If we allocated a new module, log the function code ranges for perf:
    if (insertionResult.second)
        logPerfFunctions(moduleProtos, insertionResult.first->getModuleBaseAddress(), insertionResult.first->getNativeProtos());

    // Bind the native protos and acquire an owning reference for each:
    const uint32_t protosBound = bindNativeProtos<false>(moduleProtos, insertionResult.first->getNativeProtos());
    insertionResult.first->addRefs(protosBound);

    return {CodeGenCompilationResult::Success, protosBound};
}

VmCodeGenData& SharedCodeGenContext::getVmData(lua_State* L)
{
    CODEGEN_ASSERT(L == L->global->mainthread);

    std::unique_lock lock{vmDataMutex};
    std::unique_ptr<VmCodeGenData>& data = vmData[L];

    if (!data)
        data = std::make_unique<VmCodeGenData>();

    return *data;
}

void SharedCodeGenContext::onCloseState(lua_State* L) noexcept
{
    CODEGEN_ASSERT(L == L->global->mainthread);

    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        // The lifetime of the SharedCodeGenContext is managed separately from the VMs that use it
        // When a VM is destroyed, only its runtime build data is removed
        std::unique_lock lock{vmDataMutex};

        vmData.erase(L);
    }
}

void SharedCodeGenContext::onDestroyFunction(void* execdata) noexcept
{
    getNativeProtoExecDataHeader(static_cast<const uint32_t*>(execdata)).nativeModule->release();
}

[[nodiscard]] UniqueSharedCodeGenContext createSharedCodeGenContext()
{
    return createSharedCodeGenContext(size_t(FInt::LuauCodeGenBlockSize), size_t(FInt::LuauCodeGenMaxTotalSize), nullptr, nullptr);
}

[[nodiscard]] UniqueSharedCodeGenContext createSharedCodeGenContext(AllocationCallback* allocationCallback, void* allocationCallbackContext)
{
    return createSharedCodeGenContext(
        size_t(FInt::LuauCodeGenBlockSize), size_t(FInt::LuauCodeGenMaxTotalSize), allocationCallback, allocationCallbackContext
    );
}

[[nodiscard]] UniqueSharedCodeGenContext createSharedCodeGenContext(
    size_t blockSize,
    size_t maxTotalSize,
    AllocationCallback* allocationCallback,
    void* allocationCallbackContext
)
{
    UniqueSharedCodeGenContext codeGenContext{new SharedCodeGenContext{blockSize, maxTotalSize, nullptr, nullptr}};

    if (!codeGenContext->initHeaderFunctions())
        return {};

    return codeGenContext;
}

void destroySharedCodeGenContext(const SharedCodeGenContext* codeGenContext) noexcept
{
    delete codeGenContext;
}

void SharedCodeGenContextDeleter::operator()(const SharedCodeGenContext* codeGenContext) const noexcept
{
    destroySharedCodeGenContext(codeGenContext);
}


[[nodiscard]] static BaseCodeGenContext* getCodeGenContext(lua_State* L) noexcept
{
    return static_cast<BaseCodeGenContext*>(L->global->ecb.context);
}

static void onCloseState(lua_State* L)
{
    CODEGEN_ASSERT(L == L->global->mainthread);
    getCodeGenContext(L)->onCloseState(L);
    L->global->ecb = lua_ExecutionCallbacks{};
}

static void onDestroyFunction(lua_State* L, Proto* proto)
{
    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        BaseCodeGenContext* codeGenContext = getCodeGenContext(L);
        VmCodeGenData& vmData = codeGenContext->getVmData(L->global->mainthread);

        // If latest function is destroyed, clear its build history
        if (proto->funid != 0 && proto->optimized == nullptr)
            vmData.buildHistory.erase(proto->funid);

        codeGenContext->onDestroyFunction(proto->execdata);
    }
    else
    {
        getCodeGenContext(L)->onDestroyFunction(proto->execdata);
    }

    proto->execdata = nullptr;
    proto->exectarget = 0;
    proto->codeentry = proto->code;
}

static int onEnter(lua_State* L, Proto* proto)
{
    BaseCodeGenContext* codeGenContext = getCodeGenContext(L);

    CODEGEN_ASSERT(proto->execdata);
    CODEGEN_ASSERT(L->ci->savedpc >= proto->code && L->ci->savedpc < proto->code + proto->sizecode);

    uintptr_t target = proto->exectarget + static_cast<uint32_t*>(proto->execdata)[L->ci->savedpc - proto->code];

    // Returns 1 to finish the function in the VM
    return GateFn(codeGenContext->context.gateEntry)(L, proto, target, &codeGenContext->context);
}

static int onEnterDisabled(lua_State* L, Proto* proto)
{
    // If the function wasn't entered natively, it cannot be resumed natively later
    L->ci->flags &= ~LUA_CALLINFO_NATIVE;

    return 1;
}

// Defined in CodeGen.cpp
void onDisable(lua_State* L, Proto* proto);

static size_t getMemorySize(lua_State* L, Proto* proto)
{
    const NativeProtoExecDataHeader& execDataHeader = getNativeProtoExecDataHeader(static_cast<const uint32_t*>(proto->execdata));

    const size_t execDataSize = sizeof(NativeProtoExecDataHeader) + execDataHeader.bytecodeInstructionCount * sizeof(Instruction);

    // While execDataSize is exactly the size of the allocation we made and hold for 'execdata' field, the code size is approximate
    // This is because code+data page is shared and owned by all Proto from a single module and each one can keep the whole region alive
    // So individual Proto being freed by GC will not reflect memory use by native code correctly
    return execDataSize + execDataHeader.nativeCodeSize;
}

static char* getCounterData(lua_State* L, Proto* proto, size_t* count)
{
    CODEGEN_ASSERT(count != nullptr);

    const NativeProtoExecDataHeader& execDataHeader = getNativeProtoExecDataHeader(static_cast<const uint32_t*>(proto->execdata));

    *count = execDataHeader.extraDataCount / 4;
    return reinterpret_cast<char*>(static_cast<uint32_t*>(proto->execdata) + proto->sizecode);
}

struct NativeCounter
{
    uint32_t kind; // CodeGenCounter
    uint32_t pcpos;
    uint32_t hits;
    uint32_t data;
};
static_assert(sizeof(NativeCounter) == 4 * sizeof(uint32_t));

inline NativeCounter* getNativeCounters(Proto* proto, unsigned& count)
{
    const NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(static_cast<const uint32_t*>(proto->execdata));

    count = header.extraDataCount / 4;
    return reinterpret_cast<NativeCounter*>(static_cast<uint32_t*>(proto->execdata) + proto->sizecode);
}

static bool matchesExpectedTag(uint32_t data)
{
    uint32_t expectedTag = data >> 24;
    uint32_t tagMask = data & 0xffff;

    return expectedTag != 0 && tagMask == (1u << (expectedTag - 1));
}

static bool hasUserdataRecorded(uint32_t data)
{
    return (data >> 24) != 0;
}

static uint8_t getFirstUserdata(uint32_t data)
{
    return uint8_t((data >> 24) - 1); // Tag is stored with +1 to recognize unset tag
}

static bool isUserdataPolymorphic(uint32_t data)
{
    return (data & 1) == 1;
}

static bool counterSignalsRebuild(CodeGenCounter kind, uint32_t data)
{
    if (kind == CodeGenCounter::VmRegTagMismatch)
        return !matchesExpectedTag(data);

    if (kind == CodeGenCounter::VmRegUserdataTag)
        return hasUserdataRecorded(data);

    return false;
}

static void examineFunction(lua_State* L, Proto* proto)
{
    // Fast exit if target function never executed
    if (proto->execcount == 0)
        return;

    if ((proto->execflags & PEF_DEBUGLOCKED) != 0 || proto->optimized != nullptr || proto->funid == 0)
    {
        proto->execflags |= PEF_EXECLOCKED;
        return;
    }

    BaseCodeGenContext* codeGenContext = getCodeGenContext(L);
    VmCodeGenData& vmData = codeGenContext->getVmData(L->global->mainthread);

    if (!vmData.runtimeRebuildEnabled)
    {
        proto->execflags |= PEF_EXECLOCKED;
        return;
    }

    // If function is not native, we check if VM promotion is enabled and we reached the threshold
    if (proto->execdata == nullptr)
    {
        if (vmData.promoteVmFunctions)
        {
            if (proto->execcount >= kNativeCompilationHitThreshold)
                vmData.protosToRebuild.insert(proto);
        }
        else
        {
            proto->execflags |= PEF_EXECLOCKED;
        }

        return;
    }

    unsigned counterCount = 0;
    NativeCounter* counters = getNativeCounters(proto, counterCount);

    // If function compilation didn't get any counters, there is no need to examine it any more
    if (counterCount == 0)
    {
        proto->execflags |= PEF_EXECLOCKED;
        return;
    }

    for (size_t i = 0; i < counterCount; i++)
    {
        NativeCounter& counter = counters[i];
        CodeGenCounter kind = CodeGenCounter(counter.kind);

        if (counter.hits >= kRebuildCounterHits && counterSignalsRebuild(kind, counter.data))
        {
            vmData.protosToRebuild.insert(proto);
            break; // one rebuild signal is enough for a whole Proto
        }
    }
}

template<typename T>
static T* findRecordedInfo(std::vector<T>& items, uint32_t pcpos, uint8_t reg)
{
    auto it = std::find_if(
        items.begin(),
        items.end(),
        [&](const T& item)
        {
            return item.pcpos == pcpos && item.reg == reg;
        }
    );

    return it != items.end() ? &*it : nullptr;
}

// Adds info recorded at runtime into the overall function history
static void mergeRecordedInfo(FunctionBuildHistory& history, Proto* proto)
{
    unsigned counterCount = 0;
    NativeCounter* counters = getNativeCounters(proto, counterCount);

    for (size_t i = 0; i < counterCount; i++)
    {
        NativeCounter& counter = counters[i];
        CodeGenCounter kind = CodeGenCounter(counter.kind);

        if (counter.hits <= kReliableFeedbackHits)
            continue;

        uint8_t vmReg = uint8_t(counter.data >> 16);

        switch (kind)
        {
        case CodeGenCounter::VmRegTagMismatch:
        {
            uint16_t tagMask = uint16_t(counter.data & 0xffff);

            if (tagMask == 0 || matchesExpectedTag(counter.data))
                break;

            if (RecordedRegTags* item = findRecordedInfo(history.recordedTags, counter.pcpos, vmReg))
            {
                item->tagMask |= tagMask;
                item->hits += counter.hits;
            }
            else
            {
                history.recordedTags.push_back({counter.pcpos, vmReg, tagMask, counter.hits});
            }
            break;
        }
        case CodeGenCounter::VmRegUserdataTag:
        {
            if ((counter.data >> 24) == 0)
                break;

            uint8_t tag = getFirstUserdata(counter.data);
            bool polymorphic = isUserdataPolymorphic(counter.data);

            if (RecordedUserdataTag* item = findRecordedInfo(history.recordedUserdataTags, counter.pcpos, vmReg))
            {
                item->polymorphic |= polymorphic || item->tag != tag;
                item->hits += counter.hits;
            }
            else
            {
                history.recordedUserdataTags.push_back({counter.pcpos, vmReg, tag, polymorphic, counter.hits});
            }
            break;
        }
        default:
            break;
        }
    }
}

// Clears the counters to get a fresh runtime recording and stop hitting the same function until new data is gathered
static void resetRecordedCounters(Proto* proto)
{
    unsigned counterCount = 0;
    NativeCounter* counters = getNativeCounters(proto, counterCount);

    for (size_t i = 0; i < counterCount; i++)
    {
        NativeCounter& counter = counters[i];

        switch (CodeGenCounter(counter.kind))
        {
        case CodeGenCounter::VmRegTagMismatch:
            counter.hits = 0;
            counter.data &= ~0xffffu; // Keep the expected tag and the VM register, clear the tag mask
            break;
        case CodeGenCounter::VmRegUserdataTag:
            counter.hits = 0;
            counter.data &= 0xff0000u; // Keep the VM register, clear the tag and flags
            break;
        default:
            break;
        }
    }
}

static uint8_t getUserdataTagBytecodeType(lua_State* L, uint8_t tag)
{
    if (tag >= LUA_UTAG_LIMIT || L->global->ecb.gettypemapping == nullptr)
        return LBC_TYPE_ANY;

    LuaTable* mt = L->global->udatamt[tag];

    if (mt == nullptr)
        return LBC_TYPE_ANY;

    const TValue* name = luaH_getstr(mt, L->global->tmname[TM_TYPE]);

    if (!ttisstring(name))
        return LBC_TYPE_ANY;

    uint8_t type = L->global->ecb.gettypemapping(L, svalue(name), tsvalue(name)->len);

    return isCustomUserdataBytecodeType(type) ? type : LBC_TYPE_ANY;
}

static const char* getUserdataName(lua_State* L, uint8_t tag)
{
    if (tag == LUA_UTAG_LIMIT + 1)
        return "proxy";

    if (tag >= LUA_UTAG_LIMIT)
        return "invalid tag";

    LuaTable* mt = L->global->udatamt[tag];

    if (mt == nullptr)
        return "no name assigned";

    const TValue* name = luaH_getstr(mt, L->global->tmname[TM_TYPE]);

    if (!ttisstring(name))
        return "invalid name";

    return svalue(name);
}

// Converts aggregated recorded history into bytecode feedback usable at translation time
static void computeFeedback(lua_State* L, const FunctionBuildHistory& history, BytecodeFeedback& feedback)
{
    for (const RecordedRegTags& item : history.recordedTags)
    {
        // Polymorphic sites cannot be specialized for a single tag
        if ((item.tagMask & (item.tagMask - 1)) != 0)
            continue;

        uint8_t tag = 0;
        while ((item.tagMask & (1u << tag)) == 0)
            tag++;

        feedback.tags.push_back({item.pcpos, item.reg, tag});
    }

    std::sort(
        feedback.tags.begin(),
        feedback.tags.end(),
        [](const BytecodeTagFeedback& a, const BytecodeTagFeedback& b)
        {
            return a.pcpos != b.pcpos ? a.pcpos < b.pcpos : a.reg < b.reg;
        }
    );

    for (const RecordedUserdataTag& item : history.recordedUserdataTags)
    {
        if (item.polymorphic)
            feedback.userdataTypes.push_back({item.pcpos, item.reg, 0, LBC_TYPE_ANY});
        else
            feedback.userdataTypes.push_back({item.pcpos, item.reg, item.tag, getUserdataTagBytecodeType(L, item.tag)});
    }

    std::sort(
        feedback.userdataTypes.begin(),
        feedback.userdataTypes.end(),
        [](const BytecodeUserdataFeedback& a, const BytecodeUserdataFeedback& b)
        {
            return a.pcpos != b.pcpos ? a.pcpos < b.pcpos : a.reg < b.reg;
        }
    );
}

[[nodiscard]] static CompilationResult compileProtos(
    const std::optional<ModuleId>& moduleId,
    lua_State* L,
    BaseCodeGenContext* codeGenContext,
    const std::vector<Proto*>& protos,
    const CompilationOptions& options,
    CompilationStats* stats,
    const std::vector<BytecodeFeedback>* feedback
);

static void logEventSimple(VmCodeGenData& vmData, Proto* p, const char* message)
{
    const char* name = p->debugname ? getstr(p->debugname) : "<anonymous>";
    std::string full =
        FFlag::LuauCodegenPromoExtras ? format("%s:%d %s", name, p->linedefined, message) : format("%s:%d %s\n", name, p->linedefined, message);

    vmData.options.runtimeBuildLog(vmData.options.runtimeBuildContext, full);
}

static void logEventFull(lua_State* L, VmCodeGenData& vmData, Proto* p, FunctionBuildHistory& history)
{
    const char* name = p->debugname ? getstr(p->debugname) : "<anonymous>";
    std::string full = format("%s:%d rebuild %u/%u\n", name, p->linedefined, history.rebuildCount, kMaxFunctionRebuilds);

    for (const auto& item : history.recordedTags)
    {
        formatAppend(full, "  line %d R%d tags={", luaG_getline(p, item.pcpos), item.reg);

        bool comma = false;

        for (int tag = 0; tag < LUA_T_COUNT; tag++)
        {
            if ((item.tagMask & (1 << tag)) == 0)
                continue;

            formatAppend(full, "%s%s", comma ? ", " : "", lua_typename(L, tag));
            comma = true;
        }

        formatAppend(full, "} (%llu hits)\n", (unsigned long long)item.hits);
    }

    for (const auto& item : history.recordedUserdataTags)
    {
        int line = luaG_getline(p, item.pcpos);
        unsigned long long hits = (unsigned long long)item.hits;

        if (item.polymorphic)
            full += format("  line %d R%d userdata tags polymorphic (%llu hits)\n", line, item.reg, hits);
        else
            full += format("  line %d R%d userdata tag %d (%s) (%llu hits)\n", line, item.reg, item.tag, getUserdataName(L, item.tag), hits);
    }

    vmData.options.runtimeBuildLog(vmData.options.runtimeBuildContext, full);
}

static void commitFunctions(lua_State* L)
{
    BaseCodeGenContext* codeGenContext = getCodeGenContext(L);

    VmCodeGenData& vmData = codeGenContext->getVmData(L->global->mainthread);

    // Interpreted functions are compiled in place, native functions are rebuilt into a copy
    struct PendingBuild
    {
        Proto* proto = nullptr;
        Proto* copy = nullptr;
        uint32_t execCount = 0;
    };

    std::vector<PendingBuild> builds;
    std::vector<Proto*> buildProtos;
    std::vector<BytecodeFeedback> buildFeedback;

    for (Proto* proto : vmData.protosToRebuild)
    {
        CODEGEN_ASSERT(proto->funid != 0);

        // Rechecking failure conditions since the time function was examined
        if ((proto->execflags & PEF_DEBUGLOCKED) != 0 || proto->optimized != nullptr)
        {
            proto->execflags |= PEF_EXECLOCKED;
            continue;
        }

        // Promote VM function to native
        if (proto->execdata == nullptr)
        {
            builds.push_back({proto, nullptr, proto->execcount});
            buildProtos.push_back(proto);
            buildFeedback.emplace_back();
            proto->execcount = 0;

            if (FFlag::LuauCodegenPromoExtras && vmData.options.runtimeBuildLog)
                logEventSimple(vmData, proto, "promoting to native");
            continue;
        }

        FunctionBuildHistory& history = vmData.buildHistory[proto->funid];

        // Initial history setup
        if (history.sizecode == 0)
            history.sizecode = proto->sizecode;

        // Reset history if it was recorded for a different form of the function
        if (history.sizecode != proto->sizecode)
        {
            if (vmData.options.runtimeBuildLog)
                logEventSimple(vmData, proto, "code size changed, resetting runtime feedback history");

            history.sizecode = proto->sizecode;
            history.recordedTags.clear();
            history.recordedUserdataTags.clear();
            history.lastFeedback = {};
        }

        mergeRecordedInfo(history, proto);
        resetRecordedCounters(proto);

        BytecodeFeedback feedback;
        computeFeedback(L, history, feedback);

        // Rebuilding with the same feedback would produce the same code
        if (feedback == history.lastFeedback)
            continue;

        // Increase rebuild count immediately so that any errors in the process below don't skip an increment
        ++history.rebuildCount;

        if (vmData.options.runtimeBuildLog)
            logEventFull(L, vmData, proto, history);

        if (history.rebuildCount >= kMaxFunctionRebuilds)
        {
            proto->execflags |= PEF_EXECLOCKED;
            vmData.buildHistory.erase(proto->funid);
        }

        // Create a copy of the Proto so that already executing functions keep running old code
        struct CopyContext
        {
            Proto* source = nullptr;
            Proto* copy = nullptr;

            static void run(lua_State* L, void* ud)
            {
                CopyContext* ctx = static_cast<CopyContext*>(ud);
                ctx->copy = luaF_cloneproto(L, ctx->source);
            }
        } ctx = {proto};

        int status = luaD_rawrunprotected(L, &CopyContext::run, &ctx);
        CODEGEN_ASSERT(status == LUA_OK || status == LUA_ERRMEM);

        if (status != LUA_OK)
            continue;

        builds.push_back({proto, ctx.copy, 0});
        buildProtos.push_back(ctx.copy);
        buildFeedback.push_back(std::move(feedback));
    }

    vmData.protosToRebuild.clear();

    if (builds.empty())
        return;

    if (vmData.options.runtimeBuildLog)
        vmData.options.runtimeBuildLog(vmData.options.runtimeBuildContext, format("building %d proto(s)", int(buildProtos.size())));

    CompilationStats stats{};

    if (FFlag::LuauCodegenPromoExtras)
        stats.functionsTotal = uint32_t(buildProtos.size());

    CompilationResult result = compileProtos({}, L, codeGenContext, buildProtos, vmData.options, &stats, &buildFeedback);

    DenseHashSet<uint32_t> failedFunctions;

    for (const ProtoCompilationFailure& failure : result.protoFailures)
    {
        switch (failure.result)
        {
        case CodeGenCompilationResult::CodeGenOverflowInstructionLimit:
            // Instruction limit can be hit for the whole batch, so we recheck individual limit here
            if (failure.irInstCount >= unsigned(FInt::CodegenHeuristicsInstructionLimit.value))
                failedFunctions.insert(failure.funid);
            break;
        case CodeGenCompilationResult::CodeGenOverflowBlockLimit:
        case CodeGenCompilationResult::CodeGenOverflowBlockInstructionLimit:
        case CodeGenCompilationResult::CodeGenLoweringFailure:
            failedFunctions.insert(failure.funid);
            break;
        default:
            break;
        }
    }

    for (const PendingBuild& build : builds)
    {
        // Finalization failure cannot be attributed to a specific function, so lock the entire batch
        if (result.result == CodeGenCompilationResult::CodeGenAssemblerFinalizationFailure || failedFunctions.contains(build.proto->funid))
        {
            build.proto->execflags |= PEF_EXECLOCKED;
            vmData.buildHistory.erase(build.proto->funid);

            if (vmData.options.runtimeBuildLog)
                logEventSimple(vmData, build.proto, "failed to compile");
        }
    }

    if (vmData.options.runtimeBuildResult)
        vmData.options.runtimeBuildResult(vmData.options.runtimeBuildContext, result, stats);

    if (result.result != CodeGenCompilationResult::Success)
    {
        if (vmData.options.runtimeBuildLog)
            vmData.options.runtimeBuildLog(vmData.options.runtimeBuildContext, format("batch failed to compile - status %d", int(result.result)));

        return;
    }

    for (size_t i = 0; i < builds.size(); i++)
    {
        Proto* proto = builds[i].proto;
        Proto* copy = builds[i].copy;

        // Initial VM to native promotion is performed in place, so we don't need to switch Proto to the optimized version
        if (copy == nullptr)
            continue;

        // This function failed to compile natively
        if (copy->execdata == nullptr)
            continue;

        copy->deoptimized = proto;
        proto->optimized = copy;
        luaC_objbarrier(L, proto, copy);

        // Only update history for the functions which haven't reached a limit
        if ((proto->execflags & PEF_EXECLOCKED) == 0)
        {
            FunctionBuildHistory& history = vmData.buildHistory[proto->funid];
            history.lastFeedback = std::move(buildFeedback[i]);
        }
    }
}

static void examineFunctionSafe(lua_State* L, Proto* proto) noexcept
{
    try
    {
        examineFunction(L, proto);
    }
    catch (const std::exception&)
    {
        // Function will be examined again later
    }
}

static void commitFunctionsSafe(lua_State* L) noexcept
{
    try
    {
        commitFunctions(L);
    }
    catch (const std::exception&)
    {
        // Pending functions are dropped, they will be examined again when they reach the thresholds
        getCodeGenContext(L)->getVmData(L->global->mainthread).protosToRebuild.clear();
    }
}

static void initializeExecutionCallbacks(lua_State* L, BaseCodeGenContext* codeGenContext) noexcept
{
    CODEGEN_ASSERT(codeGenContext != nullptr);

    lua_ExecutionCallbacks* ecb = &L->global->ecb;

    ecb->context = codeGenContext;
    ecb->close = onCloseState;
    ecb->destroy = onDestroyFunction;
    ecb->enter = onEnter;
    ecb->disable = onDisable;
    ecb->getmemorysize = getMemorySize;
    ecb->getcounterdata = getCounterData;

    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        ecb->examinefunction = examineFunctionSafe;
        ecb->commitfunctions = commitFunctionsSafe;
    }
}

void create(lua_State* L)
{
    return create(L, size_t(FInt::LuauCodeGenBlockSize), size_t(FInt::LuauCodeGenMaxTotalSize), nullptr, nullptr);
}

void create(lua_State* L, AllocationCallback* allocationCallback, void* allocationCallbackContext)
{
    return create(L, size_t(FInt::LuauCodeGenBlockSize), size_t(FInt::LuauCodeGenMaxTotalSize), allocationCallback, allocationCallbackContext);
}

void create(lua_State* L, size_t blockSize, size_t maxTotalSize, AllocationCallback* allocationCallback, void* allocationCallbackContext)
{
    std::unique_ptr<StandaloneCodeGenContext> codeGenContext =
        std::make_unique<StandaloneCodeGenContext>(blockSize, maxTotalSize, allocationCallback, allocationCallbackContext);

    if (!codeGenContext->initHeaderFunctions())
        return;

    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        // Reserve VM data
        codeGenContext->getVmData(L->global->mainthread);
    }

    initializeExecutionCallbacks(L, codeGenContext.release());
}

void create(lua_State* L, SharedCodeGenContext* codeGenContext)
{
    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        // Reserve VM data
        codeGenContext->getVmData(L->global->mainthread);
    }

    initializeExecutionCallbacks(L, codeGenContext);
}

[[nodiscard]] static NativeProtoExecDataPtr createNativeProtoExecData(Proto* proto, const IrBuilder& ir)
{
    uint32_t extraDataCount = uint32_t(ir.function.extraNativeData.size());

    NativeProtoExecDataPtr nativeExecData = createNativeProtoExecData(proto->sizecode, extraDataCount);

    uint32_t instTarget = ir.function.entryLocation;
    uint32_t unassignedOffset = ir.function.endLocation - instTarget;

    for (int i = 0; i < proto->sizecode; ++i)
    {
        const BytecodeMapping& bcMapping = ir.function.bcMapping[i];

        CODEGEN_ASSERT(bcMapping.asmLocation >= instTarget);

        if (bcMapping.asmLocation != ~0u)
            nativeExecData[i] = bcMapping.asmLocation - instTarget;
        else
            nativeExecData[i] = unassignedOffset;
    }

    // After the instruction offsets, custom native data is placed
    for (uint32_t i = 0; i < extraDataCount; i++)
        nativeExecData[proto->sizecode + i] = ir.function.extraNativeData[i];

    // Set first instruction offset to 0 so that entering this function still
    // executes any generated entry code.
    nativeExecData[0] = 0;

    NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(nativeExecData.get());
    header.entryOffsetOrAddress = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(instTarget));
    header.bytecodeId = uint32_t(proto->bytecodeid);
    header.bytecodeInstructionCount = proto->sizecode;
    header.extraDataCount = extraDataCount;

    return nativeExecData;
}

template<typename AssemblyBuilder>
[[nodiscard]] static NativeProtoExecDataPtr createNativeFunction(
    LogBuilder* logger,
    AssemblyBuilder& build,
    ModuleHelpers& helpers,
    Proto* proto,
    uint32_t& irInstCount,
    uint32_t& totalIrInstCount,
    const CompilationOptions& options,
    CodeGenCompilationResult& result,
    const VmEnvironmentInfo& envInfo,
    const BytecodeFeedback* feedback
)
{
    IrBuilder ir(options.hooks, envInfo);

    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        ir.function.recordFeedback = options.runtimeFeedback;

        if (feedback)
            ir.function.feedback = *feedback;
    }

    ir.buildFunctionIr(proto);

    if (FFlag::LuauCodegenRuntimeFeedback)
    {
        irInstCount = uint32_t(ir.function.instructions.size());

        if (totalIrInstCount + irInstCount >= unsigned(FInt::CodegenHeuristicsInstructionLimit.value))
        {
            result = CodeGenCompilationResult::CodeGenOverflowInstructionLimit;
            return {};
        }

        totalIrInstCount += irInstCount;
    }
    else
    {
        unsigned instCount = unsigned(ir.function.instructions.size());

        if (totalIrInstCount + instCount >= unsigned(FInt::CodegenHeuristicsInstructionLimit.value))
        {
            result = CodeGenCompilationResult::CodeGenOverflowInstructionLimit;
            return {};
        }

        totalIrInstCount += instCount;
    }

    AssemblyOptions assemblyOptions;
    assemblyOptions.compilationOptions = options;

    if (!lowerFunction(ir, logger, build, helpers, proto, assemblyOptions, /* stats */ nullptr, result))
    {
        return {};
    }

    return createNativeProtoExecData(proto, ir);
}

[[nodiscard]] static CompilationResult compileInternal(
    const std::optional<ModuleId>& moduleId,
    lua_State* L,
    int idx,
    const CompilationOptions& options,
    CompilationStats* stats
)
{
    CODEGEN_ASSERT(lua_isLfunction(L, idx));
    const TValue* func = luaA_toobject(L, idx);

    Proto* root = clvalue(func)->l.p;

    if ((options.flags & CodeGen_OnlyNativeModules) != 0 && (root->flags & LPF_NATIVE_MODULE) == 0 && (root->flags & LPF_NATIVE_FUNCTION) == 0)
        return CompilationResult{CodeGenCompilationResult::NotNativeModule};

    BaseCodeGenContext* codeGenContext = getCodeGenContext(L);
    if (codeGenContext == nullptr)
        return CompilationResult{CodeGenCompilationResult::CodeGenNotInitialized};

    std::vector<Proto*> protos;
    gatherFunctions(protos, root, options.flags, root->flags & LPF_NATIVE_FUNCTION);

    // Skip protos that have been compiled during previous invocations of CodeGen::compile
    protos.erase(
        std::remove_if(
            protos.begin(),
            protos.end(),
            [](Proto* p)
            {
                return p == nullptr || p->execdata != nullptr;
            }
        ),
        protos.end()
    );

    if (protos.empty())
        return CompilationResult{CodeGenCompilationResult::NothingToCompile};

    if (stats != nullptr)
        stats->functionsTotal = uint32_t(protos.size());

    if (moduleId.has_value())
    {
        if (std::optional<ModuleBindResult> existingModuleBindResult = codeGenContext->tryBindExistingModule(*moduleId, protos))
        {
            if (stats != nullptr)
                stats->functionsBound = existingModuleBindResult->functionsBound;

            return CompilationResult{existingModuleBindResult->compilationResult};
        }
    }

    return compileProtos(moduleId, L, codeGenContext, protos, options, stats, nullptr);
}

[[nodiscard]] static CompilationResult compileProtos(
    const std::optional<ModuleId>& moduleId,
    lua_State* L,
    BaseCodeGenContext* codeGenContext,
    const std::vector<Proto*>& protos,
    const CompilationOptions& options,
    CompilationStats* stats,
    const std::vector<BytecodeFeedback>* feedbacks
)
{
    CODEGEN_ASSERT(feedbacks == nullptr || feedbacks->size() == protos.size());

    double startTime = lua_clock();

#if defined(CODEGEN_TARGET_A64)
    static unsigned int cpuFeatures = getCpuFeaturesA64();
    A64::AssemblyBuilderA64 build(/* logger= */ nullptr, cpuFeatures);
#else
    static unsigned int cpuFeatures = getCpuFeaturesX64();
    X64::AssemblyBuilderX64 build(/* logger= */ nullptr, cpuFeatures);
#endif

    ModuleHelpers helpers;
#if defined(CODEGEN_TARGET_A64)
    A64::assembleHelpers(/* logger= */ nullptr, build, helpers);
#else
    X64::assembleHelpers(/* logger= */ nullptr, build, helpers);
#endif

    VmEnvironmentInfo envInfo;
    envInfo.hasPcall = L->global->builtinPcall != nullptr;
    envInfo.hasXpcall = L->global->builtinXpcall != nullptr;

    CompilationResult compilationResult;

    std::vector<NativeProtoExecDataPtr> nativeProtos;
    nativeProtos.reserve(protos.size());

    std::vector<Proto*> compiledProtos;
    if (FFlag::LuauCodegenRuntimeFeedback)
        compiledProtos.reserve(protos.size());

    uint32_t totalIrInstCount = 0;

    for (size_t i = 0; i != protos.size(); ++i)
    {
        CodeGenCompilationResult protoResult = CodeGenCompilationResult::Success;
        uint32_t irInstCount = 0;

        const BytecodeFeedback* feedback = feedbacks ? &(*feedbacks)[i] : nullptr;

        NativeProtoExecDataPtr nativeExecData =
            createNativeFunction(nullptr, build, helpers, protos[i], irInstCount, totalIrInstCount, options, protoResult, envInfo, feedback);

        if (nativeExecData != nullptr)
        {
            nativeProtos.push_back(std::move(nativeExecData));
            if (FFlag::LuauCodegenRuntimeFeedback)
                compiledProtos.push_back(protos[i]);
        }
        else if (FFlag::LuauCodegenRuntimeFeedback)
        {
            Proto* p = protos[i];
            const char* debugname = p->debugname ? getstr(p->debugname) : "";

            compilationResult.protoFailures.push_back({protoResult, debugname, p->linedefined, p->bytecodeid, p->funid, irInstCount});
        }
        else
        {
            compilationResult.protoFailures.push_back(
                {protoResult, protos[i]->debugname ? getstr(protos[i]->debugname) : "", protos[i]->linedefined}
            );
        }
    }

    // Very large modules might result in overflowing a jump offset; in this
    // case we currently abandon the entire module
    if (!build.finalize())
    {
        compilationResult.result = CodeGenCompilationResult::CodeGenAssemblerFinalizationFailure;
        return compilationResult;
    }

    // If no functions were assembled, we don't need to allocate/copy executable pages for helpers
    if (nativeProtos.empty())
        return compilationResult;

    if (stats != nullptr)
    {
        for (const NativeProtoExecDataPtr& nativeExecData : nativeProtos)
        {
            NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(nativeExecData.get());

            stats->bytecodeSizeBytes += header.bytecodeInstructionCount * sizeof(Instruction);

            // Account for the native -> bytecode instruction offsets mapping:
            stats->nativeMetadataSizeBytes += header.bytecodeInstructionCount * sizeof(uint32_t);
        }

        stats->functionsCompiled += uint32_t(nativeProtos.size());
        stats->nativeCodeSizeBytes += build.code.size() * sizeof(build.code[0]);
        stats->nativeDataSizeBytes += build.data.size();

        stats->compilationTimeSec = lua_clock() - startTime;
    }

    for (size_t i = 0; i < nativeProtos.size(); ++i)
    {
        NativeProtoExecDataHeader& header = getNativeProtoExecDataHeader(nativeProtos[i].get());

        uint32_t begin = uint32_t(reinterpret_cast<uintptr_t>(header.entryOffsetOrAddress));
        uint32_t end = i + 1 < nativeProtos.size() ? uint32_t(uintptr_t(getNativeProtoExecDataHeader(nativeProtos[i + 1].get()).entryOffsetOrAddress))
                                                   : uint32_t(build.code.size() * sizeof(build.code[0]));

        CODEGEN_ASSERT(begin < end);

        header.nativeCodeSize = end - begin;
    }

    const ModuleBindResult bindResult = codeGenContext->bindModule(
        moduleId,
        !FFlag::LuauCodegenRuntimeFeedback || moduleId ? protos : compiledProtos,
        std::move(nativeProtos),
        reinterpret_cast<const uint8_t*>(build.data.data()),
        build.data.size(),
        reinterpret_cast<const uint8_t*>(build.code.data()),
        build.code.size() * sizeof(build.code[0])
    );

    if (stats != nullptr)
        stats->functionsBound = bindResult.functionsBound;

    if (bindResult.compilationResult != CodeGenCompilationResult::Success)
        compilationResult.result = bindResult.compilationResult;

    return compilationResult;
}

CompilationResult compile(const ModuleId& moduleId, lua_State* L, int idx, const CompilationOptions& options, CompilationStats* stats)
{
    return compileInternal(moduleId, L, idx, options, stats);
}

CompilationResult compile(lua_State* L, int idx, const CompilationOptions& options, CompilationStats* stats)
{
    return compileInternal({}, L, idx, options, stats);
}

CompilationResult compile(lua_State* L, int idx, unsigned int flags, CompilationStats* stats)
{
    return compileInternal({}, L, idx, CompilationOptions{flags}, stats);
}

CompilationResult compile(const ModuleId& moduleId, lua_State* L, int idx, unsigned int flags, CompilationStats* stats)
{
    return compileInternal(moduleId, L, idx, CompilationOptions{flags}, stats);
}

[[nodiscard]] bool isNativeExecutionEnabled(lua_State* L)
{
    return getCodeGenContext(L) != nullptr && L->global->ecb.enter == onEnter;
}

void setNativeExecutionEnabled(lua_State* L, bool enabled)
{
    if (getCodeGenContext(L) != nullptr)
        L->global->ecb.enter = enabled ? onEnter : onEnterDisabled;
}

static uint8_t userdataRemapperWrap(lua_State* L, const char* str, size_t len)
{
    if (BaseCodeGenContext* codegenCtx = getCodeGenContext(L))
    {
        uint8_t index = codegenCtx->userdataRemapper(codegenCtx->userdataRemappingContext, str, len);

        if (index < (LBC_TYPE_TAGGED_USERDATA_END - LBC_TYPE_TAGGED_USERDATA_BASE))
            return LBC_TYPE_TAGGED_USERDATA_BASE + index;
    }

    return LBC_TYPE_USERDATA;
}

void setUserdataRemapper(lua_State* L, void* context, UserdataRemapperCallback cb)
{
    if (BaseCodeGenContext* codegenCtx = getCodeGenContext(L))
    {
        codegenCtx->userdataRemappingContext = context;
        codegenCtx->userdataRemapper = cb;

        L->global->ecb.gettypemapping = cb ? userdataRemapperWrap : nullptr;
    }
}

void enableRuntimeCompilation(lua_State* L, const CompilationOptions& options, bool promoteVmFunctions)
{
    if (BaseCodeGenContext* codeGenContext = getCodeGenContext(L))
    {
        VmCodeGenData& vmData = codeGenContext->getVmData(L->global->mainthread);
        vmData.options = options;
        vmData.runtimeRebuildEnabled = true;
        vmData.promoteVmFunctions = promoteVmFunctions;
    }
}

} // namespace CodeGen
} // namespace Luau
