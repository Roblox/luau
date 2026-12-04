// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/Compiler.h"
#include "Luau/BytecodeBuilder.h"
#include "Luau/StringUtils.h"

#include "ScopedFlags.h"

#include "doctest.h"

#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace Luau
{
std::string rep(const std::string& s, size_t n);
}

LUAU_FASTINT(LuauCompileInlineDepth)
LUAU_FASTINT(LuauCompileInlineThreshold)
LUAU_FASTINT(LuauCompileInlineThresholdMaxBoost)
LUAU_FASTINT(LuauCompileLoopUnrollThreshold)
LUAU_FASTINT(LuauCompileLoopUnrollThresholdMaxBoost)
LUAU_FASTINT(LuauRecursionLimit)
LUAU_FASTFLAG(LuauCompileTableFoldFix)
LUAU_FASTFLAG(LuauCompileResolveAliasChains)
LUAU_FASTFLAG(LuauExportValueSyntax)
LUAU_FASTFLAG(LuauNoInline)
LUAU_FASTFLAG(LuauOptimizeExportTable)
LUAU_FASTFLAG(LuauExportedTypesParticipateInScc)
LUAU_FASTFLAG(LuauExperimentalIfLocalSyntax)
LUAU_FASTFLAG(LuauCompileTableBuiltinsCreateClear)
LUAU_FASTFLAG(LuauExperimentalWhileLocalSyntax)
LUAU_FASTFLAG(LuauCompileCapturedCallTarget)
LUAU_FASTFLAG(LuauCompileLoopUnrollNegativeZero)
LUAU_FASTFLAG(LuauCompileConstantRecordFix)
LUAU_FASTFLAG(LuauCompileConstantModelIife)

using namespace Luau;

static void luauLibraryConstantLookup(const char* library, const char* member, Luau::CompileConstant* constant)
{
    // While 'vector' is built-in, because of LUA_VECTOR_SIZE VM configuration, compiler cannot provide the right default by itself
    if (strcmp(library, "vector") == 0)
    {
        if (strcmp(member, "zero") == 0)
            return Luau::setCompileConstantVector(constant, 0.0f, 0.0f, 0.0f, 0.0f);

        if (strcmp(member, "one") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 1.0f, 1.0f, 0.0f);
    }

    if (strcmp(library, "Vector3") == 0)
    {
        if (strcmp(member, "one") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 1.0f, 1.0f, 0.0f);

        if (strcmp(member, "xAxis") == 0)
            return Luau::setCompileConstantVector(constant, 1.0f, 0.0f, 0.0f, 0.0f);
    }

    if (strcmp(library, "test") == 0)
    {
        if (strcmp(member, "some_nil") == 0)
            return Luau::setCompileConstantNil(constant);

        if (strcmp(member, "some_boolean") == 0)
            return Luau::setCompileConstantBoolean(constant, true);

        if (strcmp(member, "some_number") == 0)
            return Luau::setCompileConstantNumber(constant, 4.75);

        if (strcmp(member, "some_string") == 0)
            return Luau::setCompileConstantString(constant, "test", 4);
    }
}

static std::string compileFunction(const char* source, uint32_t id, int optimizationLevel = 1, int typeInfoLevel = 0)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = optimizationLevel;
    options.typeInfoLevel = typeInfoLevel;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";

    static const char* kLibrariesWithConstants[] = {"vector", "Vector3", "test", nullptr};
    options.librariesWithKnownMembers = kLibrariesWithConstants;

    options.libraryMemberConstantCb = luauLibraryConstantLookup;

    Luau::compileOrThrow(bcb, source, options);

    return bcb.dumpFunction(id);
}

static std::string compileFunction0(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, source);

    return bcb.dumpFunction(0);
}

static std::string compileFunctionConstants(const char* source, uint32_t id)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Constants);

    Luau::compileOrThrow(bcb, source);

    return bcb.dumpFunction(id);
}

static std::string compileFunction0Constants(const char* source)
{
    return compileFunctionConstants(source, 0);
}

static std::string compileFunction0Coverage(const char* source, int level)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);

    Luau::CompileOptions opts;
    opts.coverageLevel = level;
    Luau::compileOrThrow(bcb, source, opts);

    return bcb.dumpFunction(0);
}

static std::string compileTypeTable(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions opts;
    opts.vectorType = "Vector3";
    opts.typeInfoLevel = 1;
    Luau::compileOrThrow(bcb, source, opts);

    return bcb.dumpTypeInfo();
}

static std::string compileWithRemarks(const char* source)
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Source | Luau::BytecodeBuilder::Dump_Remarks);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    return bcb.dumpSourceRemarks();
}

struct RecursionLimitFixture
{
    void checkLimit(const std::string& code, const std::string& message)
    {
        if (findLimit)
        {
            for (int limit = 100; limit < reps; limit += 10)
            {
                ScopedFastInt flag{FInt::LuauRecursionLimit, limit};

                try
                {
                    Luau::compileOrThrow(bcb, code);
                }
                catch (std::exception& e)
                {
                    if (e.what() != message)
                    {
                        MESSAGE("Exception with wrong message at depth of ", limit);
                        break;
                    }
                }
                catch (...)
                {
                    MESSAGE("Limit at depth of ", limit);
                    break;
                }
            }
        }
        else
        {
            CHECK_THROWS_AS_MESSAGE(Luau::compileOrThrow(bcb, code), std::exception, message);
        }
    }

    // The test forcibly pushes the stack limit during compilation; in NoOpt, the stack consumption is much larger so we need to reduce the limit to
    // not overflow the C stack. When ASAN is enabled, stack consumption increases even more.
#if defined(LUAU_ENABLE_ASAN)
    ScopedFastInt flag{FInt::LuauRecursionLimit, 200};
#elif defined(_NOOPT) || defined(_DEBUG)
    ScopedFastInt flag{FInt::LuauRecursionLimit, 300};
#endif

    Luau::BytecodeBuilder bcb;
    int reps = 1500;

    // Use in a test to find what the current limit is (increase reps if it's higher than the default value)
    bool findLimit = false;
};

TEST_SUITE_BEGIN("Compiler");

TEST_CASE("BytecodeIsStable")
{
    // As noted in Bytecode.h, all enums used for bytecode storage and serialization are order-sensitive
    // Adding entries in the middle will typically pass the tests but break compatibility
    // This test codifies this by validating that in each enum, the last (or close-to-last) entry has a fixed encoding

    // This test will need to get occasionally revised to "move" the checked enum entries forward as we ship newer versions
    // When doing so, please add *new* checks for more recent bytecode versions and keep existing checks in place.

    // Bytecode ops (serialized & in-memory)
    CHECK(LOP_FASTCALL2K == 75); // bytecode v1
    CHECK(LOP_JUMPXEQKS == 80);  // bytecode v3

    // Bytecode fastcall ids (serialized & in-memory)
    // Note: these aren't strictly bound to specific bytecode versions, but must monotonically increase to keep backwards compat
    CHECK(LBF_VECTOR == 54);
    CHECK(LBF_TOSTRING == 63);
    CHECK(LBF_BUFFER_WRITEF64 == 77);
    CHECK(LBF_VECTOR_MAX == 88);
    CHECK(LBF_TABLE_CREATE == 133);
    CHECK(LBF_TABLE_CLEAR == 134);

    // Bytecode capture type (serialized & in-memory)
    CHECK(LCT_UPVAL == 2); // bytecode v1

    // Bytecode constants (serialized)
    CHECK(LBC_CONSTANT_CLOSURE == 6); // bytecode v1

    // Bytecode type encoding (serialized & in-memory)
    // Note: these *can* change retroactively *if* type version is bumped, but probably shouldn't
    LUAU_ASSERT(LBC_TYPE_BUFFER == 9); // type version 1
    CHECK(LBC_TYPE_INTEGER_DEPRECATED == 10); // reserved serialized ID for the retired integer type
    CHECK(LBC_TYPE_CLASS == 11);
    CHECK(LBC_TYPE_OBJECT == 12);
}

TEST_CASE("CompileToBytecode")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "return 5, 6.5");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADN R0 5
LOADK R1 K0 [6.5]
RETURN R0 2
)");

    CHECK_EQ("\n" + bcb.dumpEverything(), R"(
Function 0 (??):
LOADN R0 5
LOADK R1 K0 [6.5]
RETURN R0 2

)");
}

TEST_CASE("CompileError")
{
    std::string source = "local " + rep("a,", 300) + "a = ...";

    // fails to parse
    std::string bc1 = Luau::compile(source + " !#*$!#$^&!*#&$^*");

    // parses, but fails to compile (too many locals)
    std::string bc2 = Luau::compile(source);

    // 0 acts as a special marker for error bytecode
    CHECK_EQ(bc1[0], 0);
    CHECK_EQ(bc2[0], 0);
}

TEST_CASE("LocalsDirectReference")
{
    CHECK_EQ("\n" + compileFunction0("local a return a"), R"(
LOADNIL R0
RETURN R0 1
)");
}

TEST_CASE("BasicFunction")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "local function foo(a, b) return b end");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
DUPCLOSURE R0 K0 ['foo']
RETURN R0 0
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
RETURN R1 1
)");
}

TEST_CASE("BasicFunctionCall")
{

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, "local function foo(a, b) return b end function test() return foo(2) end");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
GETUPVAL R0 U0
LOADN R1 2
CALL R0 1 -1
RETURN R0 -1
)");
}

TEST_CASE("FunctionCallOptimization")
{
    // direct call into local
    CHECK_EQ("\n" + compileFunction0("local foo = math.foo()"), R"(
GETIMPORT R0 2 [math.foo]
CALL R0 0 1
RETURN R0 0
)");

    // direct call into temp
    CHECK_EQ("\n" + compileFunction0("local foo = math.foo(math.bar())"), R"(
GETIMPORT R0 2 [math.foo]
GETIMPORT R1 4 [math.bar]
CALL R1 0 -1
CALL R0 -1 1
RETURN R0 0
)");

    // can't directly call into local since foo might be used as arguments of caller
    CHECK_EQ("\n" + compileFunction0("local foo foo = math.foo(foo)"), R"(
LOADNIL R0
GETIMPORT R1 2 [math.foo]
MOVE R2 R0
CALL R1 1 1
MOVE R0 R1
RETURN R0 0
)");
}

TEST_CASE("ReflectionBytecode")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local part = Instance.new('Part', workspace)
part.Size = Vector3.new(1, 2, 3)
return part.Size.Z * part:GetMass()
)"),
        R"(
GETIMPORT R0 2 [Instance.new]
LOADK R1 K3 ['Part']
GETIMPORT R2 5 [workspace]
CALL R0 2 1
GETIMPORT R1 7 [Vector3.new]
LOADN R2 1
LOADN R3 2
LOADN R4 3
CALL R1 3 1
SETTABLEKS R1 R0 K8 ['Size']
GETTABLEKS R2 R0 K8 ['Size']
GETTABLEKS R2 R2 K9 ['Z']
NAMECALL R3 R0 K10 ['GetMass']
CALL R3 1 1
MUL R1 R2 R3
RETURN R1 1
)"
    );
}

TEST_CASE("ImportCall")
{
    CHECK_EQ("\n" + compileFunction0("return math.max(1, 2)"), R"(
LOADN R1 1
FASTCALL2K 18 R1 K0 L0 [2]
LOADK R2 K0 [2]
GETIMPORT R0 3 [math.max]
CALL R0 2 -1
L0: RETURN R0 -1
)");
}

TEST_CASE("ImportCallRedirectLocal")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local math = math
return math.max(1, 2)
)"),
        R"(
GETIMPORT R0 1 [math]
LOADN R2 1
FASTCALL2K 18 R2 K2 L0 [2]
LOADK R3 K2 [2]
GETTABLEKS R1 R0 K3 ['max']
CALL R1 2 -1
L0: RETURN R1 -1
)"
    );
}

TEST_CASE("ImportCallRedirectLocalPolyfill")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local math = math or require("math-polyfill")
return math.max(1, 2)
)"),
        R"(
GETIMPORT R0 1 [math]
JUMPIF R0 L0
GETIMPORT R0 3 [require]
LOADK R1 K4 ['math-polyfill']
CALL R0 1 1
L0: LOADN R2 1
FASTCALL2K 18 R2 K5 L1 [2]
LOADK R3 K5 [2]
GETTABLEKS R1 R0 K6 ['max']
CALL R1 2 -1
L1: RETURN R1 -1
)"
    );
}

TEST_CASE("FakeImportCall")
{

    const char* source = "math = {} function math.max() return 0 end function test() return math.max(1, 2) end";

    CHECK_EQ("\n" + compileFunction(source, 1), R"(
GETGLOBAL R0 K0 ['math']
GETTABLEKS R0 R0 K1 ['max']
LOADN R1 1
LOADN R2 2
CALL R0 2 -1
RETURN R0 -1
)");
}

TEST_CASE("AssignmentLocal")
{
    CHECK_EQ("\n" + compileFunction0("local a a = 2"), R"(
LOADNIL R0
LOADN R0 2
RETURN R0 0
)");
}

TEST_CASE("AssignmentGlobal")
{
    CHECK_EQ("\n" + compileFunction0("a = 2"), R"(
LOADN R0 2
SETGLOBAL R0 K0 ['a']
RETURN R0 0
)");
}

TEST_CASE("AssignmentTable")
{
    const char* source = "local c = ... local a = {} a.b = 2 a.b = c";

    CHECK_EQ("\n" + compileFunction0(source), R"(
GETVARARGS R0 1
NEWTABLE R1 1 0
LOADN R2 2
SETTABLEKS R2 R1 K0 ['b']
SETTABLEKS R0 R1 K0 ['b']
RETURN R0 0
)");
}

TEST_CASE("ConcatChainOptimization")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ...; return a .. b"), R"(
GETVARARGS R0 2
MOVE R3 R0
MOVE R4 R1
CONCAT R2 R3 R4
RETURN R2 1
)");

    CHECK_EQ("\n" + compileFunction0("local a, b, c = ...; return a .. b .. c"), R"(
GETVARARGS R0 3
MOVE R4 R0
MOVE R5 R1
MOVE R6 R2
CONCAT R3 R4 R6
RETURN R3 1
)");

    CHECK_EQ("\n" + compileFunction0("local a, b, c = ...; return (a .. b) .. c"), R"(
GETVARARGS R0 3
MOVE R5 R0
MOVE R6 R1
CONCAT R4 R5 R6
MOVE R5 R2
CONCAT R3 R4 R5
RETURN R3 1
)");
}

TEST_CASE("ConcatTopRegisterUse")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ...; return '{a=' .. tostring(a) .. ' b=' .. tostring(b) .. '}'"), R"(
GETVARARGS R0 2
LOADK R3 K0 ['{a=']
FASTCALL1 63 R0 L0
MOVE R5 R0
GETIMPORT R4 2 [tostring]
CALL R4 1 1
L0: LOADK R5 K3 [' b=']
FASTCALL1 63 R1 L1
MOVE R7 R1
GETIMPORT R6 2 [tostring]
CALL R6 1 1
L1: LOADK R7 K4 ['}']
CONCAT R2 R3 R7
RETURN R2 1
)");
}

TEST_CASE("ConcatTopRegisterUseShorthand")
{
    CHECK_EQ("\n" + compileFunction0("local a = \"hello \" local b, c = ...; a ..= tostring(a) .. tostring(b) return a"), R"(
LOADK R0 K0 ['hello ']
GETVARARGS R1 2
MOVE R3 R0
FASTCALL1 63 R0 L0
MOVE R5 R0
GETIMPORT R4 2 [tostring]
CALL R4 1 1
L0: FASTCALL1 63 R1 L1
MOVE R6 R1
GETIMPORT R5 2 [tostring]
CALL R5 1 1
L1: CONCAT R0 R3 R5
RETURN R0 1
)");
}

TEST_CASE("RepeatLocals")
{
    CHECK_EQ("\n" + compileFunction0("repeat local a a = 5 until a - 4 < 0 or a - 4 >= 0"), R"(
L0: LOADNIL R0
LOADN R0 5
SUBK R1 R0 K0 [4]
LOADN R2 0
JUMPIFLT R1 R2 L1
SUBK R1 R0 K0 [4]
LOADN R2 0
JUMPIFLE R2 R1 L1
JUMPBACK L0
L1: RETURN R0 0
)");
}

TEST_CASE("ForBytecode")
{
    // basic for loop: variable directly refers to internal iteration index (R2)
    CHECK_EQ("\n" + compileFunction0("for i=1,5 do print(i) end"), R"(
LOADN R2 1
LOADN R0 5
LOADN R1 1
FORNPREP R0 L1
L0: GETIMPORT R3 1 [print]
MOVE R4 R2
CALL R3 1 0
FORNLOOP R0 L0
L1: RETURN R0 0
)");

    // when you assign the variable internally, we freak out and copy the variable so that you aren't changing the loop behavior
    CHECK_EQ("\n" + compileFunction0("for i=1,5 do i = 7 print(i) end"), R"(
LOADN R2 1
LOADN R0 5
LOADN R1 1
FORNPREP R0 L1
L0: MOVE R3 R2
LOADN R3 7
GETIMPORT R4 1 [print]
MOVE R5 R3
CALL R4 1 0
FORNLOOP R0 L0
L1: RETURN R0 0
)");

    // basic for-in loop, generic version
    CHECK_EQ("\n" + compileFunction0("for word in string.gmatch(\"Hello Lua user\", \"%a+\") do print(word) end"), R"(
GETIMPORT R0 2 [string.gmatch]
LOADK R1 K3 ['Hello Lua user']
LOADK R2 K4 ['%a+']
CALL R0 2 3
FORGPREP R0 L1
L0: GETIMPORT R5 6 [print]
MOVE R6 R3
CALL R5 1 0
L1: FORGLOOP R0 L0 1
RETURN R0 0
)");

    // basic for-in loop, using inext specialization
    CHECK_EQ("\n" + compileFunction0("for k,v in ipairs({}) do print(k,v) end"), R"(
GETIMPORT R0 1 [ipairs]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_INEXT R0 L1
L0: GETIMPORT R5 3 [print]
MOVE R6 R3
MOVE R7 R4
CALL R5 2 0
L1: FORGLOOP R0 L0 2 [inext]
RETURN R0 0
)");

    // basic for-in loop, using next specialization
    CHECK_EQ("\n" + compileFunction0("for k,v in pairs({}) do print(k,v) end"), R"(
GETIMPORT R0 1 [pairs]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_NEXT R0 L1
L0: GETIMPORT R5 3 [print]
MOVE R6 R3
MOVE R7 R4
CALL R5 2 0
L1: FORGLOOP R0 L0 2
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("for k,v in next,{} do print(k,v) end"), R"(
GETIMPORT R0 1 [next]
NEWTABLE R1 0 0
LOADNIL R2
FORGPREP_NEXT R0 L1
L0: GETIMPORT R5 3 [print]
MOVE R6 R3
MOVE R7 R4
CALL R5 2 0
L1: FORGLOOP R0 L0 2
RETURN R0 0
)");
}

TEST_CASE("ForBytecodeBuiltin")
{

    // we generally recognize builtins like pairs/ipairs and emit special opcodes
    CHECK_EQ("\n" + compileFunction0("for k,v in ipairs({}) do end"), R"(
GETIMPORT R0 1 [ipairs]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP_INEXT R0 L0
L0: FORGLOOP R0 L0 2 [inext]
RETURN R0 0
)");

    // ... even if they are using a local variable
    CHECK_EQ("\n" + compileFunction0("local ip = ipairs for k,v in ip({}) do end"), R"(
GETIMPORT R0 1 [ipairs]
MOVE R1 R0
NEWTABLE R2 0 0
CALL R1 1 3
FORGPREP_INEXT R1 L0
L0: FORGLOOP R1 L0 2 [inext]
RETURN R0 0
)");

    // ... even when it's an upvalue
    CHECK_EQ("\n" + compileFunction0("local ip = ipairs function foo() for k,v in ip({}) do end end"), R"(
GETUPVAL R0 U0
NEWTABLE R1 0 0
CALLFB R0 1 3 [0]
FORGPREP_INEXT R0 L0
L0: FORGLOOP R0 L0 2 [inext]
RETURN R0 0
)");

    // but if it's reassigned then all bets are off
    CHECK_EQ("\n" + compileFunction0("local ip = ipairs ip = pairs for k,v in ip({}) do end"), R"(
GETIMPORT R0 1 [ipairs]
GETIMPORT R0 3 [pairs]
MOVE R1 R0
NEWTABLE R2 0 0
CALL R1 1 3
FORGPREP R1 L0
L0: FORGLOOP R1 L0 2
RETURN R0 0
)");

    // or if the global is hijacked
    CHECK_EQ("\n" + compileFunction0("ipairs = pairs for k,v in ipairs({}) do end"), R"(
GETIMPORT R0 1 [pairs]
SETGLOBAL R0 K2 ['ipairs']
GETGLOBAL R0 K2 ['ipairs']
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP R0 L0
L0: FORGLOOP R0 L0 2
RETURN R0 0
)");

    // or if we don't even know the global to begin with
    CHECK_EQ("\n" + compileFunction0("for k,v in unknown({}) do end"), R"(
GETIMPORT R0 1 [unknown]
NEWTABLE R1 0 0
CALL R0 1 3
FORGPREP R0 L0
L0: FORGLOOP R0 L0 2
RETURN R0 0
)");
}

TEST_CASE("TableLiterals")
{
    // empty table, note it's computed directly to target
    CHECK_EQ("\n" + compileFunction0("return {}"), R"(
NEWTABLE R0 0 0
RETURN R0 1
)");

    // we can't compute directly to target since that'd overwrite the local
    CHECK_EQ("\n" + compileFunction0("local a a = {a} return a"), R"(
LOADNIL R0
NEWTABLE R1 0 1
MOVE R2 R0
SETLIST R1 R2 1 [1]
MOVE R0 R1
RETURN R0 1
)");

    // short list
    CHECK_EQ("\n" + compileFunction0("return {1,2,3}"), R"(
NEWTABLE R0 0 3
LOADN R1 1
LOADN R2 2
LOADN R3 3
SETLIST R0 R1 3 [1]
RETURN R0 1
)");

    // long list, split into two chunks
    CHECK_EQ("\n" + compileFunction0("return {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17}"), R"(
NEWTABLE R0 0 17
LOADN R1 1
LOADN R2 2
LOADN R3 3
LOADN R4 4
LOADN R5 5
LOADN R6 6
LOADN R7 7
LOADN R8 8
LOADN R9 9
LOADN R10 10
LOADN R11 11
LOADN R12 12
LOADN R13 13
LOADN R14 14
LOADN R15 15
LOADN R16 16
SETLIST R0 R1 16 [1]
LOADN R1 17
SETLIST R0 R1 1 [17]
RETURN R0 1
)");

    // varargs; -1 indicates multret treatment; note that we don't allocate space for the ...
    CHECK_EQ("\n" + compileFunction0("return {...}"), R"(
NEWTABLE R0 0 0
GETVARARGS R1 -1
SETLIST R0 R1 -1 [1]
RETURN R0 1
)");

    // varargs with other elements; -1 indicates multret treatment; note that we don't allocate space for the ...
    CHECK_EQ("\n" + compileFunction0("return {1,2,3,...}"), R"(
NEWTABLE R0 0 3
LOADN R1 1
LOADN R2 2
LOADN R3 3
GETVARARGS R4 -1
SETLIST R0 R1 -1 [1]
RETURN R0 1
)");

    // basic literals; note that we use DUPTABLE instead of NEWTABLE
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2,c=3}"), R"(
DUPTABLE R0 6
RETURN R0 1
)");

    // literals+array
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2,3,4}"), R"(
NEWTABLE R0 2 2
LOADN R3 1
SETTABLEKS R3 R0 K0 ['a']
LOADN R3 2
SETTABLEKS R3 R0 K1 ['b']
LOADN R1 3
LOADN R2 4
SETLIST R0 R1 2 [1]
RETURN R0 1
)");

    // expression assignment
    CHECK_EQ("\n" + compileFunction0("a = 7 return {[a]=42}"), R"(
LOADN R0 7
SETGLOBAL R0 K0 ['a']
NEWTABLE R0 1 0
GETGLOBAL R1 K0 ['a']
LOADN R2 42
SETTABLE R2 R0 R1
RETURN R0 1
)");

    // table template caching; two DUPTABLES out of three use the same slot. Note that caching is order dependent
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2},{b=3,a=4},{a=5,b=6}"), R"(
DUPTABLE R0 4
DUPTABLE R1 7
DUPTABLE R2 10
RETURN R0 3
)");
}

TEST_CASE("TableLiteralsConstantPackFlag")
{
    // basic literals becomes a single duptable
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2,c=3}"), R"(
DUPTABLE R0 6
RETURN R0 1
)");

    // table template caching: now we have three unique duptables with constant values
    CHECK_EQ("\n" + compileFunction0("return {a=1,b=2},{b=3,a=4},{a=5,b=6}"), R"(
DUPTABLE R0 4
DUPTABLE R1 7
DUPTABLE R2 10
RETURN R0 3
)");
}

TEST_CASE("TableLiteralsNumberIndex")
{
    // tables with [x] compile to SETTABLEN if the index is short
    CHECK_EQ("\n" + compileFunction0("return {[2] = 2, [256] = 256, [0] = 0, [257] = 257}"), R"(
NEWTABLE R0 4 0
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 256
SETTABLEN R1 R0 256
LOADN R1 0
LOADN R2 0
SETTABLE R2 R0 R1
LOADN R1 257
LOADN R2 257
SETTABLE R2 R0 R1
RETURN R0 1
)");

    // tables with [x] where x is sequential compile to correctly sized array + SETTABLEN
    CHECK_EQ("\n" + compileFunction0("return {[1] = 1, [2] = 2}"), R"(
NEWTABLE R0 0 2
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
RETURN R0 1
)");

    // when index chain starts with 0, or isn't sequential, we disable the optimization
    CHECK_EQ("\n" + compileFunction0("return {[0] = 0, [1] = 1, [2] = 2, [42] = 42}"), R"(
NEWTABLE R0 4 0
LOADN R1 0
LOADN R2 0
SETTABLE R2 R0 R1
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 42
SETTABLEN R1 R0 42
RETURN R0 1
)");

    // we disable this optimization when the table has list elements for simplicity
    CHECK_EQ("\n" + compileFunction0("return {[1] = 1, [2] = 2, 3}"), R"(
NEWTABLE R0 2 1
LOADN R2 1
SETTABLEN R2 R0 1
LOADN R2 2
SETTABLEN R2 R0 2
LOADN R1 3
SETLIST R0 R1 1 [1]
RETURN R0 1
)");

    // we can also correctly predict the array length for mixed tables
    CHECK_EQ("\n" + compileFunction0("return {key = 1, value = 2, [1] = 42}"), R"(
NEWTABLE R0 2 1
LOADN R1 1
SETTABLEKS R1 R0 K0 ['key']
LOADN R1 2
SETTABLEKS R1 R0 K1 ['value']
LOADN R1 42
SETTABLEN R1 R0 1
RETURN R0 1
)");
}

TEST_CASE("DumpConstantsTables")
{
    CHECK_EQ(
        "\n" + compileFunction0Constants(R"(
return {a=1,b=2,c=3}, {only=42}, {first=10, second=20, third=30}
)"),
        R"(
K0: 'a'
K1: 1
K2: 'b'
K3: 2
K4: 'c'
K5: 3
K6: {['a'] = 1 #0, ['b'] = 2 #3, ['c'] = 3 #2} sizenode=4
K7: 'only'
K8: 42
K9: {['only'] = 42 #0} sizenode=1
K10: 'first'
K11: 10
K12: 'second'
K13: 20
K14: 'third'
K15: 30
K16: {['first'] = 10 #1, ['second'] = 20 #3, ['third'] = 30 #3 (conflict)} sizenode=4
DUPTABLE R0 6
DUPTABLE R1 9
DUPTABLE R2 16
RETURN R0 3
)"
    );
}

TEST_CASE("DumpConstantClass")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunctionConstants(
                   R"(
local open class Animal
    public species: string

    function live(self)
        return "I am alive"
    end
end

local class Cat extends Animal
    public breed: string

    function describe(self)
        return self.breed
    end
end

print(Cat)
    )",
                   2
               ),
        R"(
K0: 'Animal'
K1: 'species'
K2: function live
K3: 'live'
K4: '__init'
K5: class Animal (public fields: 1, public methods: 2, private fields: 0, private methods: 0)
  props:
    K1 ['species']
  methods:
    K3 ['live']
    K4 ['__init']
K6: 'Cat'
K7: 'breed'
K8: function describe
K9: 'describe'
K10: class Cat (public fields: 1, public methods: 2, private fields: 0, private methods: 0)
  props:
    K7 ['breed']
  methods:
    K9 ['describe']
    K4 ['__init']
K11: 'print'
K12: print
NEWCLASS R0 no_base K5 1 [class Animal (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
DUPCLOSURE R1 K2 ['live']
NEWCLASSMEMBER R0 R1 [public] ['live']
NEWCLASS R1 R0 K10 0 [class Cat (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
DUPCLOSURE R2 K8 ['describe']
NEWCLASSMEMBER R1 R2 [public] ['describe']
GETIMPORT R2 12 [print]
MOVE R3 R1
CALL R2 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("TableLiteralsIndexConstant")
{
    // validate that we use SETTTABLEKS for constant variable keys
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = "key", "value"
        return {[a] = 42, [b] = 0}
)"),
        R"(
NEWTABLE R0 2 0
LOADN R1 42
SETTABLEKS R1 R0 K0 ['key']
LOADN R1 0
SETTABLEKS R1 R0 K1 ['value']
RETURN R0 1
)"
    );

    // validate that we use SETTABLEN for constant variable keys *and* that we predict array size
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = 1, 2
        return {[a] = 42, [b] = 0}
)"),
        R"(
NEWTABLE R0 0 2
LOADN R1 42
SETTABLEN R1 R0 1
LOADN R1 0
SETTABLEN R1 R0 2
RETURN R0 1
)"
    );
}

TEST_CASE("TableSizePredictionBasic")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t.a = 1
t.b = 1
t.c = 1
t.d = 1
t.e = 1
t.f = 1
t.g = 1
t.h = 1
t.i = 1
)"),
        R"(
NEWTABLE R0 16 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 1
SETTABLEKS R1 R0 K1 ['b']
LOADN R1 1
SETTABLEKS R1 R0 K2 ['c']
LOADN R1 1
SETTABLEKS R1 R0 K3 ['d']
LOADN R1 1
SETTABLEKS R1 R0 K4 ['e']
LOADN R1 1
SETTABLEKS R1 R0 K5 ['f']
LOADN R1 1
SETTABLEKS R1 R0 K6 ['g']
LOADN R1 1
SETTABLEKS R1 R0 K7 ['h']
LOADN R1 1
SETTABLEKS R1 R0 K8 ['i']
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t.x = 1
t.x = 2
t.x = 3
t.x = 4
t.x = 5
t.x = 6
t.x = 7
t.x = 8
t.x = 9
)"),
        R"(
NEWTABLE R0 1 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 2
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 3
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 4
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 5
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 6
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 7
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 8
SETTABLEKS R1 R0 K0 ['x']
LOADN R1 9
SETTABLEKS R1 R0 K0 ['x']
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t[1] = 1
t[2] = 1
t[3] = 1
t[4] = 1
t[5] = 1
t[6] = 1
t[7] = 1
t[8] = 1
t[9] = 1
t[10] = 1
)"),
        R"(
NEWTABLE R0 0 10
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 1
SETTABLEN R1 R0 2
LOADN R1 1
SETTABLEN R1 R0 3
LOADN R1 1
SETTABLEN R1 R0 4
LOADN R1 1
SETTABLEN R1 R0 5
LOADN R1 1
SETTABLEN R1 R0 6
LOADN R1 1
SETTABLEN R1 R0 7
LOADN R1 1
SETTABLEN R1 R0 8
LOADN R1 1
SETTABLEN R1 R0 9
LOADN R1 1
SETTABLEN R1 R0 10
RETURN R0 0
)"
    );
}

TEST_CASE("TableSizePredictionObject")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
t.field = 1
function t:getfield()
    return self.field
end
return t
)",
                   1
               ),
        R"(
NEWTABLE R0 2 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['field']
DUPCLOSURE R1 K1 ['getfield']
SETTABLEKS R1 R0 K2 ['getfield']
RETURN R0 1
)"
    );
}

TEST_CASE("TableSizePredictionSetMetatable")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = setmetatable({}, nil)
t.field1 = 1
t.field2 = 2
return t
)"),
        R"(
NEWTABLE R1 2 0
FASTCALL2K 61 R1 K0 L0 [nil]
LOADK R2 K0 [nil]
GETIMPORT R0 2 [setmetatable]
CALL R0 2 1
L0: LOADN R1 1
SETTABLEKS R1 R0 K3 ['field1']
LOADN R1 2
SETTABLEKS R1 R0 K4 ['field2']
RETURN R0 1
)"
    );
}

TEST_CASE("TableSizePredictionLoop")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
for i=1,4 do
    t[i] = 0
end
return t
)"),
        R"(
NEWTABLE R0 0 4
LOADN R3 1
LOADN R1 4
LOADN R2 1
FORNPREP R1 L1
L0: LOADN R4 0
SETTABLE R4 R0 R3
FORNLOOP R1 L0
L1: RETURN R0 1
)"
    );
}

TEST_CASE("ReflectionEnums")
{
    CHECK_EQ("\n" + compileFunction0("return Enum.EasingStyle.Linear"), R"(
GETIMPORT R0 3 [Enum.EasingStyle.Linear]
RETURN R0 1
)");
}

TEST_CASE("CaptureSelf")
{

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
local MaterialsListClass = {}

function MaterialsListClass:_MakeToolTip(guiElement, text)
    local function updateTooltipPosition()
        self._tweakingTooltipFrame = 5
    end

    updateTooltipPosition()
end

return MaterialsListClass
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLOSURE R3 P0
CAPTURE VAL R0
MOVE R4 R3
CALLFB R4 0 0 [0]
RETURN R0 0
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R0 U0
LOADN R1 5
SETTABLEKS R1 R0 K0 ['_tweakingTooltipFrame']
RETURN R0 0
)");
}

TEST_CASE("ConditionalBasic")
{
    CHECK_EQ("\n" + compileFunction0("local a = ... if a then return 5 end"), R"(
GETVARARGS R0 1
JUMPIFNOT R0 L0
LOADN R1 5
RETURN R1 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if not a then return 5 end"), R"(
GETVARARGS R0 1
JUMPIF R0 L0
LOADN R1 5
RETURN R1 1
L0: RETURN R0 0
)");
}

TEST_CASE("ConditionalCompare")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a < b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLT R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a <= b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLE R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a > b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLT R1 R0 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a >= b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLE R1 R0 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a == b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTEQ R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if a ~= b then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFEQ R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");
}

TEST_CASE("ConditionalNot")
{
    CHECK_EQ("\n" + compileFunction0("local a, b = ... if not (not (a < b)) then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFNOTLT R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = ... if not (not (not (a < b))) then return 5 end"), R"(
GETVARARGS R0 2
JUMPIFLT R0 R1 L0
LOADN R2 5
RETURN R2 1
L0: RETURN R0 0
)");
}

TEST_CASE("ConditionalAndOr")
{
    CHECK_EQ("\n" + compileFunction0("local a, b, c = ... if a < b and b < c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFNOTLT R0 R1 L0
JUMPIFNOTLT R1 R2 L0
LOADN R3 5
RETURN R3 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a, b, c = ... if a < b or b < c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFLT R0 R1 L0
JUMPIFNOTLT R1 R2 L1
L0: LOADN R3 5
RETURN R3 1
L1: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a,b,c,d = ... if (a or b) and not (c and d) then return 5 end"), R"(
GETVARARGS R0 4
JUMPIF R0 L0
JUMPIFNOT R1 L2
L0: JUMPIFNOT R2 L1
JUMPIF R3 L2
L1: LOADN R4 5
RETURN R4 1
L2: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a,b,c = ... if a or not b or c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIF R0 L0
JUMPIFNOT R1 L0
JUMPIFNOT R2 L1
L0: LOADN R3 5
RETURN R3 1
L1: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a,b,c = ... if a and not b and c then return 5 end"), R"(
GETVARARGS R0 3
JUMPIFNOT R0 L0
JUMPIF R1 L0
JUMPIFNOT R2 L0
LOADN R3 5
RETURN R3 1
L0: RETURN R0 0
)");
}

TEST_CASE("AndOr")
{
    // codegen for constant, local, global for and
    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a and 2 return a"), R"(
LOADN R0 1
ANDK R0 R0 K0 [2]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 local b = ... a = a and b return a"), R"(
LOADN R0 1
GETVARARGS R1 1
AND R0 R0 R1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 b = 2 a = a and b return a"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIFNOT R1 L0
GETGLOBAL R1 K0 ['b']
L0: MOVE R0 R1
RETURN R0 1
)");

    // codegen for constant, local, global for or
    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a or 2 return a"), R"(
LOADN R0 1
ORK R0 R0 K0 [2]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 local b = ... a = a or b return a"), R"(
LOADN R0 1
GETVARARGS R1 1
OR R0 R0 R1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 b = 2 a = a or b return a"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIF R1 L0
GETGLOBAL R1 K0 ['b']
L0: MOVE R0 R1
RETURN R0 1
)");

    // codegen without a temp variable for and/or when we know we can assign directly into the target register
    // note: `a = a` assignment is to disable constant folding for testing purposes
    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a b = 2 local c = a and b return c"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIFNOT R1 L0
GETGLOBAL R1 K0 ['b']
L0: RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a b = 2 local c = a or b return c"), R"(
LOADN R0 1
LOADN R1 2
SETGLOBAL R1 K0 ['b']
MOVE R1 R0
JUMPIF R1 L0
GETGLOBAL R1 K0 ['b']
L0: RETURN R1 1
)");
}

TEST_CASE("AndOrFoldLeft")
{
    // constant folding and/or expression is possible even if just the left hand is constant
    CHECK_EQ("\n" + compileFunction0("local a = false return a and b"), R"(
LOADB R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = true return a or b"), R"(
LOADB R0 1
RETURN R0 1
)");

    // if right hand side is constant we can't constant fold the entire expression
    CHECK_EQ("\n" + compileFunction0("local a = false return b and a"), R"(
GETIMPORT R1 2 [b]
ANDK R0 R1 K0 [false]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = true return b or a"), R"(
GETIMPORT R1 2 [b]
ORK R0 R1 K0 [true]
RETURN R0 1
)");
}

TEST_CASE("AndOrChainCodegen")
{
    const char* source = R"(
    return
        (1 - verticalGradientTurbulence < waterLevel + .015 and Enum.Material.Sand)
        or (sandbank>0 and sandbank<1 and Enum.Material.Sand)--this for canyonbase sandbanks
        or Enum.Material.Sandstone
    )";

    CHECK_EQ("\n" + compileFunction0(source), R"(
GETIMPORT R2 2 [verticalGradientTurbulence]
SUBRK R1 K0 [1] R2
GETIMPORT R3 5 [waterLevel]
ADDK R2 R3 K3 [0.014999999999999999]
JUMPIFNOTLT R1 R2 L0
GETIMPORT R0 9 [Enum.Material.Sand]
JUMPIF R0 L2
L0: GETIMPORT R1 11 [sandbank]
LOADN R2 0
JUMPIFNOTLT R2 R1 L1
GETIMPORT R1 11 [sandbank]
LOADN R2 1
JUMPIFNOTLT R1 R2 L1
GETIMPORT R0 9 [Enum.Material.Sand]
JUMPIF R0 L2
L1: GETIMPORT R0 13 [Enum.Material.Sandstone]
L2: RETURN R0 1
)");
}

TEST_CASE("IfElseExpression")
{
    // codegen for a true constant condition
    CHECK_EQ("\n" + compileFunction0("return if true then 10 else 20"), R"(
LOADN R0 10
RETURN R0 1
)");

    // codegen for a false constant condition
    CHECK_EQ("\n" + compileFunction0("return if false then 10 else 20"), R"(
LOADN R0 20
RETURN R0 1
)");

    // codegen for a true constant condition with non-constant expressions
    CHECK_EQ("\n" + compileFunction0("return if true then {} else error()"), R"(
NEWTABLE R0 0 0
RETURN R0 1
)");

    // codegen for a false constant condition with non-constant expressions
    CHECK_EQ("\n" + compileFunction0("return if false then error() else {}"), R"(
NEWTABLE R0 0 0
RETURN R0 1
)");

    // codegen for a false (in this case 'nil') constant condition
    CHECK_EQ("\n" + compileFunction0("return if nil then 10 else 20"), R"(
LOADN R0 20
RETURN R0 1
)");

    // codegen constant if-else expression used with a binary operation involving another constant
    // The test verifies that everything constant folds down to a single constant
    CHECK_EQ("\n" + compileFunction0("return 7 + if true then 10 else 20"), R"(
LOADN R0 17
RETURN R0 1
)");

    // codegen for a non-constant condition
    CHECK_EQ("\n" + compileFunction0("return if condition then 10 else 20"), R"(
GETIMPORT R1 1 [condition]
JUMPIFNOT R1 L0
LOADN R0 10
RETURN R0 1
L0: LOADN R0 20
RETURN R0 1
)");

    // codegen for a non-constant condition using an assignment
    CHECK_EQ("\n" + compileFunction0("result = if condition then 10 else 20"), R"(
GETIMPORT R1 1 [condition]
JUMPIFNOT R1 L0
LOADN R0 10
JUMP L1
L0: LOADN R0 20
L1: SETGLOBAL R0 K2 ['result']
RETURN R0 0
)");

    // codegen for a non-constant condition using an assignment to a local variable
    CHECK_EQ("\n" + compileFunction0("local result = if condition then 10 else 20"), R"(
GETIMPORT R1 1 [condition]
JUMPIFNOT R1 L0
LOADN R0 10
RETURN R0 0
L0: LOADN R0 20
RETURN R0 0
)");

    // codegen for an if-else expression with multiple elseif's
    CHECK_EQ("\n" + compileFunction0("result = if condition1 then 10 elseif condition2 then 20 elseif condition3 then 30 else 40"), R"(
GETIMPORT R1 1 [condition1]
JUMPIFNOT R1 L0
LOADN R0 10
JUMP L3
L0: GETIMPORT R1 3 [condition2]
JUMPIFNOT R1 L1
LOADN R0 20
JUMP L3
L1: GETIMPORT R1 5 [condition3]
JUMPIFNOT R1 L2
LOADN R0 30
JUMP L3
L2: LOADN R0 40
L3: SETGLOBAL R0 K6 ['result']
RETURN R0 0
)");
}

TEST_CASE("UnaryBasic")
{
    CHECK_EQ("\n" + compileFunction0("local a = ... return not a"), R"(
GETVARARGS R0 1
NOT R1 R0
RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... return -a"), R"(
GETVARARGS R0 1
MINUS R1 R0
RETURN R1 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... return #a"), R"(
GETVARARGS R0 1
LENGTH R1 R0
RETURN R1 1
)");
}

TEST_CASE("InterpStringWithNoExpressions")
{
    CHECK_EQ(compileFunction0(R"(return "hello")"), compileFunction0("return `hello`"));
}

TEST_CASE("InterpStringZeroCost")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(local _ = `hello, {42}!`)"),
        R"(
LOADK R0 K0 ['hello, %*!']
LOADN R2 42
NAMECALL R0 R0 K1 ['format']
CALL R0 2 1
RETURN R0 0
)"
    );
}

TEST_CASE("InterpStringRegisterCleanup")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
            local a, b, c = nil, "um", "uh oh"
            a = `foo{42}`
            print(a)
        )"),

        R"(
LOADNIL R0
LOADK R1 K0 ['um']
LOADK R2 K1 ['uh oh']
LOADK R3 K2 ['foo%*']
LOADN R5 42
NAMECALL R3 R3 K3 ['format']
CALL R3 2 1
MOVE R0 R3
GETIMPORT R3 5 [print]
MOVE R4 R0
CALL R3 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("InterpStringRegisterLimit")
{
    CHECK_THROWS_AS(compileFunction0(("local a = `" + rep("{1}", 254) + "`").c_str()), std::exception);
    CHECK_NOTHROW(compileFunction0(("local a = `" + rep("{1}", 253) + "`").c_str())); // This check can be removed once the fflag is removed
}

TEST_CASE("InterpStringConstFold")
{

    CHECK_EQ(
        "\n" + compileFunction0(R"(local empty = ""; return `{empty}`)"),
        R"(
LOADK R0 K0 ['']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(local world = "world"; return `hello, {world}!`)"),
        R"(
LOADK R0 K0 ['hello, world!']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(local not_string = 42; local world = "world"; return `hello, {world} {not_string}!`)"),
        R"(
LOADK R0 K0 ['hello, world %*!']
LOADN R2 42
NAMECALL R0 R0 K1 ['format']
CALL R0 2 1
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(local not_string = 42; local str = "%s%s%s"; return `hello, {str} {not_string}!`)"),
        R"(
LOADK R0 K0 ['hello, %%s%%s%%s %*!']
LOADN R2 42
NAMECALL R0 R0 K1 ['format']
CALL R0 2 1
RETURN R0 1
)"
    );
}

TEST_CASE("ConstantFoldArith")
{
    CHECK_EQ("\n" + compileFunction0("return 10 + 2"), R"(
LOADN R0 12
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 - 2"), R"(
LOADN R0 8
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 * 2"), R"(
LOADN R0 20
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 / 2"), R"(
LOADN R0 5
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 % 2"), R"(
LOADN R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return 10 ^ 2"), R"(
LOADN R0 100
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return -(2 - 5)"), R"(
LOADN R0 3
RETURN R0 1
)");

    // nested arith expression with groups
    CHECK_EQ("\n" + compileFunction0("return (2 + 2) * 2"), R"(
LOADN R0 8
RETURN R0 1
)");
}

TEST_CASE("ConstantFoldVectorArith")
{
    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a + b", 0, 2), R"(
LOADK R0 K0 [3, 6, 11]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a - b", 0, 2), R"(
LOADK R0 K0 [-1, -2, -5]
RETURN R0 1
)");

    // Multiplication by infinity cannot be folded as it creates a non-zero value in W
    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a * n, a * b, n * b, a * math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [2, 4, 6]
LOADK R1 K1 [2, 8, 24]
LOADK R2 K2 [4, 8, 16]
LOADK R4 K4 [1, 2, 3]
MULK R3 R4 K3 [inf]
RETURN R0 4
)"
    );

    // Divisions creating an infinity in W cannot be constant-folded
    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a / n, a / b, n / b, a / math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [0.5, 1, 1.5]
LOADK R2 K1 [1, 2, 3]
LOADK R3 K2 [2, 4, 8]
DIV R1 R2 R3
LOADK R3 K2 [2, 4, 8]
DIVRK R2 K3 [2] R3
LOADK R3 K4 [0, 0, 0]
RETURN R0 4
)"
    );

    // Divisions creating an infinity in W cannot be constant-folded
    CHECK_EQ(
        "\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3), vector.create(2, 4, 8); return a // n, a // b, n // b", 0, 2),
        R"(
LOADK R0 K0 [0, 1, 1]
LOADK R2 K1 [1, 2, 3]
LOADK R3 K2 [2, 4, 8]
IDIV R1 R2 R3
LOADN R3 2
LOADK R4 K2 [2, 4, 8]
IDIV R2 R3 R4
RETURN R0 3
)"
    );

    CHECK_EQ("\n" + compileFunction("local a = vector.create(1, 2, 3); return -a", 0, 2), R"(
LOADK R0 K0 [-1, -2, -3]
RETURN R0 1
)");
}

TEST_CASE("ConstantFoldVectorArith4Wide")
{
    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a + b", 0, 2), R"(
LOADK R0 K0 [3, 6, 11, 5]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a - b", 0, 2), R"(
LOADK R0 K0 [-1, -2, -5, 3]
RETURN R0 1
)");

    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a * n, a * b, n * b, a * math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [2, 4, 6, 8]
LOADK R1 K1 [2, 8, 24, 4]
LOADK R2 K2 [4, 8, 16, 2]
LOADK R3 K3 [inf, inf, inf, inf]
RETURN R0 4
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   "local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a / n, a / b, n / b, a / math.huge", 0, 2
               ),
        R"(
LOADK R0 K0 [0.5, 1, 1.5, 2]
LOADK R1 K1 [0.5, 0.5, 0.375, 4]
LOADK R2 K2 [1, 0.5, 0.25, 2]
LOADK R3 K3 [0, 0, 0]
RETURN R0 4
)"
    );

    CHECK_EQ(
        "\n" + compileFunction("local n = 2; local a, b = vector.create(1, 2, 3, 4), vector.create(2, 4, 8, 1); return a // n, a // b, n // b", 0, 2),
        R"(
LOADK R0 K0 [0, 1, 1, 2]
LOADK R1 K1 [0, 0, 0, 4]
LOADK R2 K2 [1, 0, 0, 2]
RETURN R0 3
)"
    );

    CHECK_EQ("\n" + compileFunction("local a = vector.create(1, 2, 3, 4); return -a", 0, 2), R"(
LOADK R0 K0 [-1, -2, -3, -4]
RETURN R0 1
)");
}

TEST_CASE("ConstantFoldVectorCompare")
{
    CHECK_EQ("\n" + compileFunction("local a, b = vector.create(1, 2, 3), vector.create(1, 2, 4); return a == a, a ~= b", 0, 2), R"(
LOADB R0 1
LOADB R1 1
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("local a, b = vector.create(1, 2, 3, 4), vector.create(1, 2, 4, 8); return a == a, a ~= b", 0, 2), R"(
LOADB R0 1
LOADB R1 1
RETURN R0 2
)");

    // vectors that only differ in W can't be compared at compile time as W is not visible with LUA_VECTOR_SIZE == 3
    CHECK_EQ("\n" + compileFunction("local a, b = vector.create(1, 2, 3), vector.create(1, 2, 3, 9); return a == b, a ~= b", 0, 2), R"(
LOADK R1 K0 [1, 2, 3]
LOADK R2 K1 [1, 2, 3, 9]
JUMPIFEQ R1 R2 L0
LOADB R0 0 +1
L0: LOADB R0 1
L1: LOADK R2 K0 [1, 2, 3]
LOADK R3 K1 [1, 2, 3, 9]
JUMPIFNOTEQ R2 R3 L2
LOADB R1 0 +1
L2: LOADB R1 1
L3: RETURN R0 2
)");
}

TEST_CASE("ConstantFoldVectorComponents")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = vector.create(1, 2, 3, 4)
return a.x + a.y + a.z + a.w
)",
                   0,
                   2
               ),
        R"(
LOADN R1 6
LOADK R2 K0 [1, 2, 3, 4]
GETTABLEKS R2 R2 K1 ['w']
ADD R0 R1 R2
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = vector.create(1, 2, 3, 4)
return a.X + a.Y + a.Z + a.W
)",
                   0,
                   2
               ),
        R"(
LOADN R1 6
LOADK R2 K0 [1, 2, 3, 4]
GETTABLEKS R2 R2 K1 ['W']
ADD R0 R1 R2
RETURN R0 1
)"
    );
}

TEST_CASE("ConstantFoldStringLen")
{
    CHECK_EQ("\n" + compileFunction0("return #'string', #'', #'a', #('b')"), R"(
LOADN R0 6
LOADN R1 0
LOADN R2 1
LOADN R3 1
RETURN R0 4
)");
}

TEST_CASE("ConstantFoldCompare")
{
    // ordered comparisons
    CHECK_EQ("\n" + compileFunction0("return 1 < 1, 1 < 2"), R"(
LOADB R0 0
LOADB R1 1
RETURN R0 2
)");
    CHECK_EQ("\n" + compileFunction0("return 1 <= 1, 1 <= 2"), R"(
LOADB R0 1
LOADB R1 1
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction0("return 1 > 1, 1 > 2"), R"(
LOADB R0 0
LOADB R1 0
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction0("return 1 >= 1, 1 >= 2"), R"(
LOADB R0 1
LOADB R1 0
RETURN R0 2
)");

    // equality comparisons
    CHECK_EQ("\n" + compileFunction0("return nil == 1, nil ~= 1, nil == nil, nil ~= nil"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");

    CHECK_EQ("\n" + compileFunction0("return 2 == 1, 2 ~= 1, 1 == 1, 1 ~= 1"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");

    CHECK_EQ("\n" + compileFunction0("return true == false, true ~= false, true == true, true ~= true"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");

    CHECK_EQ("\n" + compileFunction0("return 'a' == 'b', 'a' ~= 'b', 'a' == 'a', 'a' ~= 'a'"), R"(
LOADB R0 0
LOADB R1 1
LOADB R2 1
LOADB R3 0
RETURN R0 4
)");
}

TEST_CASE("ConstantFoldLocal")
{
    // local constant propagation, including upvalues, and no propagation for mutated locals
    CHECK_EQ("\n" + compileFunction0("local a = 1 return a + a"), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = 1 a = a + a return a"), R"(
LOADN R0 1
ADD R0 R0 R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local a = 1 function foo() return a + a end", 0), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("local a = 1 function foo() return a + a end function bar() a = 5 end", 0), R"(
GETUPVAL R1 U0
GETUPVAL R2 U0
ADD R0 R1 R2
RETURN R0 1
)");

    // local values for multiple assignments
    CHECK_EQ("\n" + compileFunction0("local a return a"), R"(
LOADNIL R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = 1, 3 return a + 1, b"), R"(
LOADN R0 2
LOADN R1 3
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = 1 return a + 1, b"), R"(
LOADN R0 2
LOADNIL R1
RETURN R0 2
)");

    // local values for multiple assignments w/multret
    CHECK_EQ("\n" + compileFunction0("local a, b = ... return a + 1, b"), R"(
GETVARARGS R0 2
ADDK R2 R0 K0 [1]
MOVE R3 R1
RETURN R2 2
)");

    CHECK_EQ("\n" + compileFunction0("local a, b = 1, ... return a + 1, b"), R"(
LOADN R0 1
GETVARARGS R1 1
LOADN R2 2
MOVE R3 R1
RETURN R2 2
)");
}

TEST_CASE("ConstantFoldAndOr")
{
    // and/or constant folding when both sides are constant
    CHECK_EQ("\n" + compileFunction0("return true and 2"), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false and 2"), R"(
LOADB R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return nil and 2"), R"(
LOADNIL R0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return true or 2"), R"(
LOADB R0 1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false or 2"), R"(
LOADN R0 2
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return nil or 2"), R"(
LOADN R0 2
RETURN R0 1
)");

    // and/or constant folding when left hand side is constant
    CHECK_EQ("\n" + compileFunction0("return true and a"), R"(
GETIMPORT R0 1 [a]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false and a"), R"(
LOADB R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return true or a"), R"(
LOADB R0 1
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return false or a"), R"(
GETIMPORT R0 1 [a]
RETURN R0 1
)");

    // constant fold parts in chains of and/or statements
    CHECK_EQ("\n" + compileFunction0("return a and true and b"), R"(
GETIMPORT R0 1 [a]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
L0: RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return a or false or b"), R"(
GETIMPORT R0 1 [a]
JUMPIF R0 L0
GETIMPORT R0 3 [b]
L0: RETURN R0 1
)");
}

TEST_CASE("ConstantFoldConditionalAndOr")
{
    CHECK_EQ("\n" + compileFunction0("local a = ... if false or a then print(1) end"), R"(
GETVARARGS R0 1
JUMPIFNOT R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if not (false or a) then print(1) end"), R"(
GETVARARGS R0 1
JUMPIF R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if true and a then print(1) end"), R"(
GETVARARGS R0 1
JUMPIFNOT R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = ... if not (true and a) then print(1) end"), R"(
GETVARARGS R0 1
JUMPIF R0 L0
GETIMPORT R1 1 [print]
LOADN R2 1
CALL R1 1 0
L0: RETURN R0 0
)");
}

TEST_CASE("ConstantFoldFlowControl")
{
    // if
    CHECK_EQ("\n" + compileFunction0("if true then print(1) end"), R"(
GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("if false then print(1) end"), R"(
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("if true then print(1) else print(2) end"), R"(
GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("if false then print(1) else print(2) end"), R"(
GETIMPORT R0 1 [print]
LOADN R1 2
CALL R0 1 0
RETURN R0 0
)");

    // while
    CHECK_EQ("\n" + compileFunction0("while true do print(1) end"), R"(
L0: GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
JUMPBACK L0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("while false do print(1) end"), R"(
RETURN R0 0
)");

    // repeat
    CHECK_EQ("\n" + compileFunction0("repeat print(1) until true"), R"(
GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("repeat print(1) until false"), R"(
L0: GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
JUMPBACK L0
RETURN R0 0
)");

    // there's an odd case in repeat..until compilation where we evaluate the expression that is always false for side-effects of the left hand side
    CHECK_EQ("\n" + compileFunction0("repeat print(1) until five and false"), R"(
L0: GETIMPORT R0 1 [print]
LOADN R1 1
CALL R0 1 0
GETIMPORT R0 3 [five]
JUMPIFNOT R0 L1
L1: JUMPBACK L0
RETURN R0 0
)");
}

TEST_CASE("TerminatingConstantFoldFlowControl")
{
    // if
    CHECK_EQ(
        "\n" + compileFunction0(R"(
if true then
    return 42
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
if false then
    print("not seen")
else
    return 42
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
do
    if true then
        return 42
    end
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
do
    if true then
        return 42
    end

    if false then
        print("not seen")
    end
end

print("not reachable")
)"),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );

    // while
    CHECK_EQ(
        "\n" + compileFunction0(R"(
while true do
    if true then
        break
    end

    print("unreachable")
end

return 42
)"),
        R"(
JUMP L0
JUMPBACK L0
L0: LOADN R0 42
RETURN R0 1
)"
    );

    // return from while
    CHECK_EQ(
        "\n" + compileFunction0(R"(
while true do
    if true then
        return 42
    end

    print("unseen")
end
)"),
        R"(
L0: LOADN R0 42
RETURN R0 1
JUMPBACK L0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopBreak")
{
    // default codegen: compile breaks as unconditional jumps
    CHECK_EQ("\n" + compileFunction0("while true do if math.random() < 0.5 then break else end end"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFNOTLT R0 R1 L1
RETURN R0 0
L1: JUMPBACK L0
RETURN R0 0
)");

    // optimization: if then body is a break statement, flip the branches
    CHECK_EQ("\n" + compileFunction0("while true do if math.random() < 0.5 then break end end"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L1
JUMPBACK L0
L1: RETURN R0 0
)");
}

TEST_CASE("LoopContinue")
{
    // default codegen: compile continue as unconditional jumps
    CHECK_EQ("\n" + compileFunction0("repeat if math.random() < 0.5 then continue else end break until false error()"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFNOTLT R0 R1 L2
JUMP L1
JUMP L2
L1: JUMPBACK L0
L2: GETIMPORT R0 5 [error]
CALL R0 0 0
RETURN R0 0
)");

    // optimization: if then body is a continue statement, flip the branches
    CHECK_EQ("\n" + compileFunction0("repeat if math.random() < 0.5 then continue end break until false error()"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L1
JUMP L2
L1: JUMPBACK L0
L2: GETIMPORT R0 5 [error]
CALL R0 0 0
RETURN R0 0
)");
}

TEST_CASE("LoopContinueUntil")
{

    // it's valid to use locals defined inside the loop in until expression if they're defined before continue
    CHECK_EQ("\n" + compileFunction0("repeat local r = math.random() if r > 0.5 then continue end r = r + 0.3 until r < 0.5"), R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)");

    // it's however invalid to use locals if they are defined after continue
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    local r = math.random()
    if r > 0.5 then
        continue
    end
    local rr = r + 0.3
until rr < 0.5
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 8);
        CHECK_EQ(
            std::string(e.what()), "Local rr used in the repeat..until condition is undefined because continue statement on line 5 jumps over it"
        );
    }

    // but it's okay if continue is inside a non-repeat..until loop, or inside a loop that doesn't use the local (here `continue` just terminates
    // inner loop)
    CHECK_EQ(
        "\n" +
            compileFunction0("repeat local r = math.random() repeat if r > 0.5 then continue end r = r - 0.1 until true r = r + 0.3 until r < 0.5"),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
SUBK R0 R0 K4 [0.10000000000000001]
L1: ADDK R0 R0 K5 [0.29999999999999999]
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)"
    );

    // and it's also okay to use a local defined in the until expression as long as it's inside a function!
    CHECK_EQ(
        "\n" + compileFunction(
                   "repeat local r = math.random() if r > 0.5 then continue end r = r + 0.3 until (function() local a = r return a < 0.5 end)()", 1
               ),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: NEWCLOSURE R1 P0
CAPTURE REF R0
CALL R1 0 1
JUMPIF R1 L2
CLOSEUPVALS R0
JUMPBACK L0
L2: CLOSEUPVALS R0
RETURN R0 0
)"
    );

    // but not if the function just refers to an upvalue
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    local r = math.random()
    if r > 0.5 then
        continue
    end
    local rr = r + 0.3
until (function() return rr end)() < 0.5
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 8);
        CHECK_EQ(
            std::string(e.what()), "Local rr used in the repeat..until condition is undefined because continue statement on line 5 jumps over it"
        );
    }

    // unless that upvalue is from an outer scope
    CHECK_EQ(
        "\n" + compileFunction0(
                   "local stop = false stop = true function test() repeat local r = math.random() if r > 0.5 then "
                   "continue end r = r + 0.3 until stop or r < 0.5 end"
               ),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALLFB R0 0 1 [0]
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: GETUPVAL R1 U0
JUMPIF R1 L2
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)"
    );

    // including upvalue references from a function expression
    CHECK_EQ(
        "\n" + compileFunction(
                   "local stop = false stop = true function test() repeat local r = math.random() if r > 0.5 then continue "
                   "end r = r + 0.3 until (function() return stop or r < 0.5 end)() end",
                   1
               ),
        R"(
L0: GETIMPORT R0 2 [math.random]
CALLFB R0 0 1 [0]
LOADK R1 K3 [0.5]
JUMPIFLT R1 R0 L1
ADDK R0 R0 K4 [0.29999999999999999]
L1: NEWCLOSURE R1 P0
CAPTURE UPVAL U0
CAPTURE REF R0
CALLFB R1 0 1 [1]
JUMPIF R1 L2
CLOSEUPVALS R0
JUMPBACK L0
L2: CLOSEUPVALS R0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueIgnoresImplicitConstant")
{
    // this used to crash the compiler :(
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local _
repeat
continue
until not _
)"),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueIgnoresExplicitConstant")
{
    // Constants do not allocate locals and 'continue' validation should skip them if their lifetime already started
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local c = true
repeat
    continue
until c
)"),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueRespectsExplicitConstant")
{
    // If local lifetime hasn't started, even if it's a constant that will not receive an allocation, it cannot be jumped over
    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    do continue end

    local c = true
until c
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 6);
        CHECK_EQ(
            std::string(e.what()), "Local c used in the repeat..until condition is undefined because continue statement on line 3 jumps over it"
        );
    }
}

TEST_CASE("LoopContinueIgnoresImplicitConstantAfterInline")
{
    // Inlining might also replace some locals with constants instead of allocating them
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function inline(f)
    repeat
        continue
    until f
end

local function test(...)
    inline(true)
end

test()
)",
                   1,
                   2
               ),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueCorrectlyHandlesImplicitConstantAfterUnroll")
{
    ScopedFastInt sfi(FInt::LuauCompileLoopUnrollThreshold, 200);

    // access to implicit constant that depends on the unrolled loop constant is still invalid even though we can constant-propagate it
    try
    {
        compileFunction(
            R"(
for i = 1, 2 do
    s()
    repeat
        if i == 2 then
            continue
        end
        local x = i == 1 or a
    until f(x)
end
)",
            0,
            2
        );

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 9);
        CHECK_EQ(
            std::string(e.what()), "Local x used in the repeat..until condition is undefined because continue statement on line 6 jumps over it"
        );
    }
}

// regression tests for validateCaptures which couldn't handle trailing dead instructions (cleaned up since)
TEST_CASE("ValidateCapturesTrailingDeadCode")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function outer(x)
    if x then
        return
    else
        local y
        local _ = function() y = 1 end
        return
    end
end
)",
                   1
               ),
        R"(
JUMPIFNOT R0 L0
RETURN R0 0
L0: LOADNIL R1
NEWCLOSURE R2 P0
CAPTURE REF R1
CLOSEUPVALS R1
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
do
    local _
    function _(...) _ += _ end
    return
end
)",
                   1
               ),
        R"(
LOADNIL R0
NEWCLOSURE R0 P0
CAPTURE REF R0
CLOSEUPVALS R0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueUntilCapture")
{
    // validate continue upvalue closing behavior: continue must close locals defined in the nested scopes
    // but can't close locals defined in the loop scope - these are visible to the condition and will be closed
    // when evaluating the condition instead.
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a a = 0
repeat
    local b b = 0
    if a then
        local c
        print(function() c = 0 end)
        if a then
            continue -- must close c but not a/b
        end
        -- must close c
    end
    -- must close b but not a
until function() a = 0 b = 0 end
-- must close b on loop exit
-- must close a
)",
                   2
               ),
        R"(
LOADNIL R0
LOADN R0 0
L0: LOADNIL R1
LOADN R1 0
JUMPIFNOT R0 L2
LOADNIL R2
GETIMPORT R3 1 [print]
NEWCLOSURE R4 P0
CAPTURE REF R2
CALL R3 1 0
JUMPIFNOT R0 L1
CLOSEUPVALS R2
JUMP L2
L1: CLOSEUPVALS R2
L2: NEWCLOSURE R2 P1
CAPTURE REF R0
CAPTURE REF R1
JUMPIF R2 L3
CLOSEUPVALS R1
JUMPBACK L0
L3: CLOSEUPVALS R1
CLOSEUPVALS R0
RETURN R0 0
)"
    );

    // a simpler version of the above test doesn't need to close anything when evaluating continue
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a a = 0
repeat
    local b b = 0
    if a then
        continue -- must not close a/b
    end
    -- must close b but not a
until function() a = 0 b = 0 end
-- must close b on loop exit
-- must close a
)",
                   1
               ),
        R"(
LOADNIL R0
LOADN R0 0
L0: LOADNIL R1
LOADN R1 0
JUMPIF R0 L1
L1: NEWCLOSURE R2 P0
CAPTURE REF R0
CAPTURE REF R1
JUMPIF R2 L2
CLOSEUPVALS R1
JUMPBACK L0
L2: CLOSEUPVALS R1
CLOSEUPVALS R0
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
repeat
    if x then
    else
        continue -- does not close anything
    end

    local b = y
    function _(...)
        function b()
        end
    end

    if b then
    else
        continue -- has to close b
    end
until z()
)",
                   2
               ),
        R"(
GETVARARGS R0 3
L0: JUMPIFNOT R0 L4
JUMP L1
JUMP L4
L1: MOVE R3 R1
NEWCLOSURE R4 P0
CAPTURE REF R3
SETGLOBAL R4 K0 ['_']
JUMPIFNOT R3 L2
JUMP L3
L2: CLOSEUPVALS R3
JUMP L4
L3: CLOSEUPVALS R3
L4: MOVE R4 R2
CALL R4 0 1
JUMPIF R4 L5
JUMPBACK L0
L5: RETURN R0 0
)"
    );
}

TEST_CASE("LoopContinueEarlyCleanup")
{
    // locals after a potential 'continue' are not accessible inside the condition and can be closed at the end of a block
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local y
repeat
    local a, b
    do continue end
    local c, d
    local function x()
        return a + b + c + d
    end

    c = 2
    a = 4

    y = x
until a
)",
                   1
               ),
        R"(
LOADNIL R0
L0: LOADNIL R1
LOADNIL R2
JUMP L1
LOADNIL R3
LOADNIL R4
NEWCLOSURE R5 P0
CAPTURE REF R1
CAPTURE REF R3
LOADN R3 2
LOADN R1 4
MOVE R0 R5
CLOSEUPVALS R3
L1: JUMPIF R1 L2
CLOSEUPVALS R1
JUMPBACK L0
L2: CLOSEUPVALS R1
RETURN R0 0
)"
    );
}

TEST_CASE("AndOrOptimizations")
{
    // the OR/ORK optimization triggers for cutoff since lhs is simple
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function advancedRidgedFilter(value, cutoff)
    local cutoff = cutoff or .5
    value = value - cutoff
    return 1 - (value < 0 and -value or value) * 1 / (1 - cutoff)
end
)",
                   0
               ),
        R"(
ORK R2 R1 K0 [0.5]
SUB R0 R0 R2
LOADN R7 0
JUMPIFNOTLT R0 R7 L0
MINUS R6 R0
JUMPIF R6 L1
L0: MOVE R6 R0
L1: MULK R5 R6 K1 [1]
SUBRK R6 K1 [1] R2
DIV R4 R5 R6
SUBRK R3 K1 [1] R4
RETURN R3 1
)"
    );

    // sometimes we need to compute a boolean; this uses LOADB with an offset
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function thinSurface(surfaceGradient, surfaceThickness)
    return surfaceGradient > .5 - surfaceThickness*.4 and surfaceGradient < .5 + surfaceThickness*.4
end
)",
                   0
               ),
        R"(
LOADB R2 0
MULK R4 R1 K1 [0.40000000000000002]
SUBRK R3 K0 [0.5] R4
JUMPIFNOTLT R3 R0 L1
LOADK R4 K0 [0.5]
MULK R5 R1 K1 [0.40000000000000002]
ADD R3 R4 R5
JUMPIFLT R0 R3 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: RETURN R2 1
)"
    );

    // sometimes we need to compute a boolean; this uses LOADB with an offset for the last op, note that first op is compiled better
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function thickSurface(surfaceGradient, surfaceThickness)
    return surfaceGradient < .5 - surfaceThickness*.4 or surfaceGradient > .5 + surfaceThickness*.4
end
)",
                   0
               ),
        R"(
LOADB R2 1
MULK R4 R1 K1 [0.40000000000000002]
SUBRK R3 K0 [0.5] R4
JUMPIFLT R0 R3 L1
LOADK R4 K0 [0.5]
MULK R5 R1 K1 [0.40000000000000002]
ADD R3 R4 R5
JUMPIFLT R3 R0 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: RETURN R2 1
)"
    );

    // trivial ternary if with constants
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function testSurface(surface)
    return surface and 1 or 0
end
)",
                   0
               ),
        R"(
JUMPIFNOT R0 L0
LOADN R1 1
RETURN R1 1
L0: LOADN R1 0
RETURN R1 1
)"
    );

    // canonical saturate
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function saturate(x)
    return x < 0 and 0 or x > 1 and 1 or x
end
)",
                   0
               ),
        R"(
LOADN R2 0
JUMPIFNOTLT R0 R2 L0
LOADN R1 0
RETURN R1 1
L0: LOADN R2 1
JUMPIFNOTLT R2 R0 L1
LOADN R1 1
RETURN R1 1
L1: MOVE R1 R0
RETURN R1 1
)"
    );
}

TEST_CASE("JumpFold")
{

    // jump-to-return folding to return
    CHECK_EQ("\n" + compileFunction0("return a and 1 or 0"), R"(
GETIMPORT R1 1 [a]
JUMPIFNOT R1 L0
LOADN R0 1
RETURN R0 1
L0: LOADN R0 0
RETURN R0 1
)");

    // conditional jump in the inner if() folding to jump out of the expression (JUMPIFNOT+5 skips over all jumps, JUMP+1 skips over JUMP+0)
    CHECK_EQ("\n" + compileFunction0("if a then if b then b() else end else end d()"), R"(
GETIMPORT R0 1 [a]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
CALL R0 0 0
JUMP L0
JUMP L0
L0: GETIMPORT R0 5 [d]
CALL R0 0 0
RETURN R0 0
)");

    // same as example before but the unconditional jumps are folded with RETURN
    CHECK_EQ("\n" + compileFunction0("if a then if b then b() else end else end"), R"(
GETIMPORT R0 1 [a]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
JUMPIFNOT R0 L0
GETIMPORT R0 3 [b]
CALL R0 0 0
RETURN R0 0
RETURN R0 0
L0: RETURN R0 0
)");

    // in this example, we do *not* have a JUMP after RETURN in the if branch
    // this is important since, even though this jump is never reached, jump folding needs to be able to analyze it
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function getPerlin(x, y, z, seed, scale, raw)
local seed = seed or 0
local scale = scale or 1
if not raw then
return math.noise(x / scale + (seed * 17) + masterSeed, y / scale - masterSeed, z / scale - seed*seed)*.5 + .5 --accounts for bleeding from interpolated line
else
return math.noise(x / scale + (seed * 17) + masterSeed, y / scale - masterSeed, z / scale - seed*seed)
end
end
)",
                   0
               ),
        R"(
ORK R6 R3 K0 [0]
ORK R7 R4 K1 [1]
JUMPIF R5 L0
GETIMPORT R10 5 [math.noise]
DIV R13 R0 R7
MULK R14 R6 K6 [17]
ADD R12 R13 R14
GETIMPORT R13 8 [masterSeed]
ADD R11 R12 R13
DIV R13 R1 R7
GETIMPORT R14 8 [masterSeed]
SUB R12 R13 R14
DIV R14 R2 R7
MUL R15 R6 R6
SUB R13 R14 R15
CALLFB R10 3 1 [0]
MULK R9 R10 K2 [0.5]
ADDK R8 R9 K2 [0.5]
RETURN R8 1
L0: GETIMPORT R8 5 [math.noise]
DIV R11 R0 R7
MULK R12 R6 K6 [17]
ADD R10 R11 R12
GETIMPORT R11 8 [masterSeed]
ADD R9 R10 R11
DIV R11 R1 R7
GETIMPORT R12 8 [masterSeed]
SUB R10 R11 R12
DIV R12 R2 R7
MUL R13 R6 R6
SUB R11 R12 R13
CALL R8 3 -1
RETURN R8 -1
)"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTableConstructor")
{
    // NOTE(2025-11-25) Limit of 1510 on VS2022 optimized build

    checkLimit("a=" + rep("{", reps) + rep("}", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionNameIndex")
{
    // NOTE(2025-11-25) No parsing limit

    checkLimit("function a" + rep(".a", reps) + "() end", "Exceeded allowed recursion depth; simplify your function name to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseBinaryOp")
{
    // NOTE(2025-11-25) No parsing limit

    checkLimit("a=1" + rep("+1", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseGroupExpr")
{
    // NOTE(2025-11-25) Limit of 1590 on VS2022 optimized build

    checkLimit("a=" + rep("(", reps) + "1" + rep(")", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseDoBlock")
{
    // NOTE(2025-11-25) Limit of 2380 on VS2022 optimized build

    checkLimit(rep("do ", reps) + "print()" + rep(" end", reps), "Exceeded allowed recursion depth; simplify your block to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionArguments")
{
    // NOTE(2025-11-25) Limit of 1070 on VS2022 optimized build

    checkLimit(rep("a(", reps) + "42" + rep(")", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseReturnTableConstructor")
{
    // NOTE(2025-11-25) Limit of 1510 on VS2022 optimized build

    checkLimit(
        "return " + rep("{", reps) + "42" + rep("}", reps), "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseWhile")
{
    // NOTE(2025-11-25) Limit of 2380 on VS2022 optimized build

    checkLimit(
        rep("while true do ", reps) + "print()" + rep(" end", reps),
        "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFor")
{
    // NOTE(2025-11-25) Limit of 1130 on VS2022 optimized build

    checkLimit(
        rep("for i=1,1 do ", reps) + "print()" + rep(" end", reps),
        "Exceeded allowed recursion depth; simplify your expression to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionStatement")
{
    // NOTE(2025-11-25) Limit of 1150 on VS2022 optimized build

    checkLimit(
        rep("function a() ", reps) + "print()" + rep(" end", reps), "Exceeded allowed recursion depth; simplify your block to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseFunctionExpr")
{
    // NOTE(2025-11-25) Limit of 1380 on VS2022 optimized build

    checkLimit(
        "return " + rep("function() return ", reps) + "42" + rep(" end", reps),
        "Exceeded allowed recursion depth; simplify your block to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationGroup")
{
    // NOTE(2025-11-25) Limit of 1650 on VS2022 optimized build

    checkLimit(
        "local f: " + rep("(", reps) + "nil" + rep(")", reps),
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationFunction")
{
    // NOTE(2025-11-25) Limit of 2810 on VS2022 optimized build

    checkLimit("local f: () " + rep("-> ()", reps), "Exceeded allowed recursion depth; simplify your type annotation to make the code compile");
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationTable")
{
    // NOTE(2025-11-25) Limit of 2000 on VS2022 optimized build

    checkLimit(
        "local f: " + rep("{x:", reps) + "nil" + rep("}", reps),
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE_FIXTURE(RecursionLimitFixture, "RecursionParseTypeAnnotationIntersectionGroup")
{
    // NOTE(2025-11-25) Limit of 1990 on VS2022 optimized build

    checkLimit(
        "local f: " + rep("(nil & ", reps) + "nil" + rep(")", reps),
        "Exceeded allowed recursion depth; simplify your type annotation to make the code compile"
    );
}

TEST_CASE("ArrayIndexLiteral")
{
    CHECK_EQ("\n" + compileFunction0("local arr = {} return arr[0], arr[1], arr[256], arr[257]"), R"(
NEWTABLE R0 0 0
LOADN R2 0
GETTABLE R1 R0 R2
GETTABLEN R2 R0 1
GETTABLEN R3 R0 256
LOADN R5 257
GETTABLE R4 R0 R5
RETURN R1 4
)");

    CHECK_EQ("\n" + compileFunction0("local arr = {} local b = ... arr[0] = b arr[1] = b arr[256] = b arr[257] = b"), R"(
NEWTABLE R0 0 1
GETVARARGS R1 1
LOADN R2 0
SETTABLE R1 R0 R2
SETTABLEN R1 R0 1
SETTABLEN R1 R0 256
LOADN R2 257
SETTABLE R1 R0 R2
RETURN R0 0
)");
}

TEST_CASE("NestedFunctionCalls")
{
    CHECK_EQ("\n" + compileFunction0("function clamp(t,a,b) return math.min(math.max(t,a),b) end"), R"(
FASTCALL2 18 R0 R1 L0
MOVE R5 R0
MOVE R6 R1
GETIMPORT R4 2 [math.max]
CALL R4 2 1
L0: FASTCALL2 19 R4 R2 L1
MOVE R5 R2
GETIMPORT R3 4 [math.min]
CALL R3 2 -1
L1: RETURN R3 -1
)");
}

TEST_CASE("UpvaluesLoopsBytecode")
{

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    for i=1,10 do
        i = i
        foo(function() return i end)
        if bar then
            break
        end
    end
    return 0
end
)",
                   1
               ),
        R"(
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L2
L0: MOVE R3 R2
GETIMPORT R4 1 [foo]
NEWCLOSURE R5 P0
CAPTURE REF R3
CALLFB R4 1 0 [0]
GETIMPORT R4 3 [bar]
JUMPIFNOT R4 L1
CLOSEUPVALS R3
JUMP L2
L1: CLOSEUPVALS R3
FORNLOOP R0 L0
L2: LOADN R0 0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    for i in ipairs(data) do
        i = i
        foo(function() return i end)
        if bar then
            break
        end
    end
    return 0
end
)",
                   1
               ),
        R"(
GETIMPORT R0 1 [ipairs]
GETIMPORT R1 3 [data]
CALLFB R0 1 3 [0]
FORGPREP_INEXT R0 L2
L0: GETIMPORT R5 5 [foo]
NEWCLOSURE R6 P0
CAPTURE REF R3
CALLFB R5 1 0 [1]
GETIMPORT R5 7 [bar]
JUMPIFNOT R5 L1
CLOSEUPVALS R3
JUMP L3
L1: CLOSEUPVALS R3
L2: FORGLOOP R0 L0 1 [inext]
L3: LOADN R0 0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    local i = 0
    while i < 5 do
        local j
        j = i
        foo(function() return j end)
        i = i + 1
        if bar then
            break
        end
    end
    return 0
end
)",
                   1
               ),
        R"(
LOADN R0 0
L0: LOADN R1 5
JUMPIFNOTLT R0 R1 L2
LOADNIL R1
MOVE R1 R0
GETIMPORT R2 1 [foo]
NEWCLOSURE R3 P0
CAPTURE REF R1
CALLFB R2 1 0 [0]
ADDK R0 R0 K2 [1]
GETIMPORT R2 4 [bar]
JUMPIFNOT R2 L1
CLOSEUPVALS R1
JUMP L2
L1: CLOSEUPVALS R1
JUMPBACK L0
L2: LOADN R1 0
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    local i = 0
    repeat
        local j
        j = i
        foo(function() return j end)
        i = i + 1
        if bar then
            break
        end
    until i < 5
    return 0
end
)",
                   1
               ),
        R"(
LOADN R0 0
L0: LOADNIL R1
MOVE R1 R0
GETIMPORT R2 1 [foo]
NEWCLOSURE R3 P0
CAPTURE REF R1
CALLFB R2 1 0 [0]
ADDK R0 R0 K2 [1]
GETIMPORT R2 4 [bar]
JUMPIFNOT R2 L1
CLOSEUPVALS R1
JUMP L3
L1: LOADN R2 5
JUMPIFLT R0 R2 L2
CLOSEUPVALS R1
JUMPBACK L0
L2: CLOSEUPVALS R1
L3: LOADN R1 0
RETURN R1 1
)"
    );
}

TEST_CASE("TypeAliasing")
{
    Luau::BytecodeBuilder bcb;
    Luau::CompileOptions options;
    Luau::ParseOptions parseOptions;
    CHECK_NOTHROW(Luau::compileOrThrow(bcb, "type A = number local a: A = 1", options, parseOptions));
}

TEST_CASE("TypeFunction")
{
    Luau::BytecodeBuilder bcb;
    Luau::CompileOptions options;
    Luau::ParseOptions parseOptions;
    CHECK_NOTHROW(Luau::compileOrThrow(bcb, "type function a() return types.any end", options, parseOptions));
}

TEST_CASE("NoTypeFunctionsInBytecode")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
type function a() return types.any end
function b() return 2 end
return b()
)");

    CHECK_EQ("\n" + bcb.dumpEverything(), R"(
Function 0 (b):
LOADN R0 2
RETURN R0 1

Function 1 (??):
DUPCLOSURE R0 K0 ['b']
SETGLOBAL R0 K1 ['b']
GETGLOBAL R0 K1 ['b']
CALL R0 0 -1
RETURN R0 -1

)");
}

TEST_CASE("DebugLineInfo")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local kSelectedBiomes = {
    ['Mountains'] = true,
    ['Canyons'] = true,
    ['Dunes'] = true,
    ['Arctic'] = true,
    ['Lavaflow'] = true,
    ['Hills'] = true,
    ['Plains'] = true,
    ['Marsh'] = true,
    ['Water'] = true,
}
local result = ""
for k in pairs(kSelectedBiomes) do
    result = result .. k
end
return result
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: NEWTABLE R0 16 0
3: LOADB R1 1
3: SETTABLEKS R1 R0 K0 ['Mountains']
4: LOADB R1 1
4: SETTABLEKS R1 R0 K1 ['Canyons']
5: LOADB R1 1
5: SETTABLEKS R1 R0 K2 ['Dunes']
6: LOADB R1 1
6: SETTABLEKS R1 R0 K3 ['Arctic']
7: LOADB R1 1
7: SETTABLEKS R1 R0 K4 ['Lavaflow']
8: LOADB R1 1
8: SETTABLEKS R1 R0 K5 ['Hills']
9: LOADB R1 1
9: SETTABLEKS R1 R0 K6 ['Plains']
10: LOADB R1 1
10: SETTABLEKS R1 R0 K7 ['Marsh']
11: LOADB R1 1
11: SETTABLEKS R1 R0 K8 ['Water']
13: LOADK R1 K9 ['']
14: GETIMPORT R2 11 [pairs]
14: MOVE R3 R0
14: CALL R2 1 3
14: FORGPREP_NEXT R2 L1
15: L0: MOVE R7 R1
15: MOVE R8 R5
15: CONCAT R1 R7 R8
14: L1: FORGLOOP R2 L0 1
17: RETURN R1 1
)");
}

TEST_CASE("DebugLineInfoFor")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
for
i
in
1
,
2
,
3
do
print(i)
end
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
5: LOADN R0 1
7: LOADN R1 2
9: LOADN R2 3
9: FORGPREP R0 L1
11: L0: GETIMPORT R5 1 [print]
11: MOVE R6 R3
11: CALL R5 1 0
2: L1: FORGLOOP R0 L0 1
13: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoWhile")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local count = 0
while true do
    count += 1
    if count > 1 then
        print("done!")
        break
    end
end
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: LOADN R0 0
4: L0: ADDK R0 R0 K0 [1]
5: LOADN R1 1
5: JUMPIFNOTLT R1 R0 L1
6: GETIMPORT R1 2 [print]
6: LOADK R2 K3 ['done!']
6: CALL R1 1 0
7: RETURN R0 0
3: L1: JUMPBACK L0
10: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoRepeatUntil")
{
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
local f = 0
repeat
    f += 1
    if f == 1 then
        print(f)
    else
        f = 0
    end
until f == 0
)",
                   0
               ),
        R"(
2: LOADN R0 0
4: L0: ADDK R0 R0 K0 [1]
5: JUMPXEQKN R0 K0 L1 NOT [1]
6: GETIMPORT R1 2 [print]
6: MOVE R2 R0
6: CALL R1 1 0
6: JUMP L2
8: L1: LOADN R0 0
10: L2: JUMPXEQKN R0 K3 L3 [0]
10: JUMPBACK L0
11: L3: RETURN R0 0
)"
    );
}

TEST_CASE("DebugLineInfoSubTable")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Value1, Value2, Value3 = ...
local Table = {}

Table.SubTable["Key"] = {
    Key1 = Value1,
    Key2 = Value2,
    Key3 = Value3,
    Key4 = true,
}
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 3
3: NEWTABLE R3 0 0
5: GETTABLEKS R4 R3 K0 ['SubTable']
5: DUPTABLE R5 6
6: SETTABLEKS R0 R5 K1 ['Key1']
7: SETTABLEKS R1 R5 K2 ['Key2']
8: SETTABLEKS R2 R5 K3 ['Key3']
5: SETTABLEKS R5 R4 K7 ['Key']
11: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoCall")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Foo = ...

Foo:Bar(
    1,
    2,
    3)
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 1
5: LOADN R3 1
6: LOADN R4 2
7: LOADN R5 3
4: NAMECALL R1 R0 K0 ['Bar']
4: CALL R1 4 0
8: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoCallChain")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Foo = ...

Foo
:Bar(1)
:Baz(2)
.Qux(3)
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 1
5: LOADN R3 1
5: NAMECALL R1 R0 K0 ['Bar']
5: CALL R1 2 1
6: LOADN R3 2
6: NAMECALL R1 R1 K1 ['Baz']
6: CALL R1 2 1
7: GETTABLEKS R1 R1 K2 ['Qux']
7: LOADN R2 3
7: CALL R1 1 0
8: RETURN R0 0
)");
}

TEST_CASE("DebugLineInfoFastCall")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
local Foo, Bar = ...

return
    math.max(
        Foo,
        Bar)
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: GETVARARGS R0 2
5: FASTCALL2 18 R0 R1 L0
5: MOVE R3 R0
5: MOVE R4 R1
5: GETIMPORT R2 2 [math.max]
5: CALL R2 2 -1
5: L0: RETURN R2 -1
)");
}

TEST_CASE("DebugLineInfoAssignment")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines);
    Luau::compileOrThrow(bcb, R"(
   local a = { b = { c = { d = 3 } } }

a
["b"]
["c"]
["d"] = 4
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
2: DUPTABLE R0 1
2: DUPTABLE R1 3
2: DUPTABLE R2 6
2: SETTABLEKS R2 R1 K2 ['c']
2: SETTABLEKS R1 R0 K0 ['b']
5: GETTABLEKS R2 R0 K0 ['b']
6: GETTABLEKS R1 R2 K2 ['c']
7: LOADN R2 4
7: SETTABLEKS R2 R1 K4 ['d']
8: RETURN R0 0
)");
}

TEST_CASE("DebugSource")
{
    const char* source = R"(
local kSelectedBiomes = {
    ['Mountains'] = true,
    ['Canyons'] = true,
    ['Dunes'] = true,
    ['Arctic'] = true,
    ['Lavaflow'] = true,
    ['Hills'] = true,
    ['Plains'] = true,
    ['Marsh'] = true,
    ['Water'] = true,
}
local result = ""
for k in pairs(kSelectedBiomes) do
    result = result .. k
end
return result
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Source);
    bcb.setDumpSource(source);

    Luau::compileOrThrow(bcb, source);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
    2: local kSelectedBiomes = {
NEWTABLE R0 16 0
    3:     ['Mountains'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K0 ['Mountains']
    4:     ['Canyons'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K1 ['Canyons']
    5:     ['Dunes'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K2 ['Dunes']
    6:     ['Arctic'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K3 ['Arctic']
    7:     ['Lavaflow'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K4 ['Lavaflow']
    8:     ['Hills'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K5 ['Hills']
    9:     ['Plains'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K6 ['Plains']
   10:     ['Marsh'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K7 ['Marsh']
   11:     ['Water'] = true,
LOADB R1 1
SETTABLEKS R1 R0 K8 ['Water']
   13: local result = ""
LOADK R1 K9 ['']
   14: for k in pairs(kSelectedBiomes) do
GETIMPORT R2 11 [pairs]
MOVE R3 R0
CALL R2 1 3
FORGPREP_NEXT R2 L1
   15:     result = result .. k
L0: MOVE R7 R1
MOVE R8 R5
CONCAT R1 R7 R8
   14: for k in pairs(kSelectedBiomes) do
L1: FORGLOOP R2 L0 1
   17: return result
RETURN R1 1
)");
}

TEST_CASE("DebugLocals")
{
    const char* source = R"(
function foo(e, f, x, y, z)
    local a = 1 + x
    for i=1,3 do
        print(i)
    end
    for k,v in pairs() do
        print(k, v)
    end
    do
        local b = 2 + y
        print(b)
    end
    do
        local c = 2 + z
        print(b) -- doesn't use 'c'
    end
    local function inner()
        return inner, a
    end
    return a
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
local 0 (i): reg 8, start pc 6 line 5, end pc 10 line 5
local 1 (k): reg 9, start pc 17 line 8, end pc 22 line 8
local 2 (v): reg 10, start pc 17 line 8, end pc 22 line 8
local 3 (b): reg 6, start pc 27 line 12, end pc 31 line 12
local 4 (c): reg 6, start pc 34 line 16, end pc 39 line 16
local 5 (e): reg 0, start pc 0 line 3, end pc 43 line 21
local 6 (f): reg 1, start pc 0 line 3, end pc 43 line 21
local 7 (x): reg 2, start pc 0 line 3, end pc 43 line 21
local 8 (y): reg 3, start pc 0 line 3, end pc 43 line 21
local 9 (z): reg 4, start pc 0 line 3, end pc 43 line 21
local 10 (a): reg 5, start pc 2 line 4, end pc 43 line 21
local 11 (inner): reg 6, start pc 43 line 21, end pc 43 line 21
3: LOADN R6 1
3: ADD R5 R6 R2
4: LOADN R8 1
4: LOADN R6 3
4: LOADN R7 1
4: FORNPREP R6 L1
5: L0: GETIMPORT R9 1 [print]
5: MOVE R10 R8
5: CALLFB R9 1 0 [0]
4: FORNLOOP R6 L0
7: L1: GETIMPORT R6 3 [pairs]
7: CALLFB R6 0 3 [1]
7: FORGPREP_NEXT R6 L3
8: L2: GETIMPORT R11 1 [print]
8: MOVE R12 R9
8: MOVE R13 R10
8: CALLFB R11 2 0 [2]
7: L3: FORGLOOP R6 L2 2
11: LOADN R7 2
11: ADD R6 R7 R3
12: GETIMPORT R7 1 [print]
12: MOVE R8 R6
12: CALLFB R7 1 0 [3]
15: LOADN R7 2
15: ADD R6 R7 R4
16: GETIMPORT R7 1 [print]
16: GETIMPORT R8 5 [b]
16: CALLFB R7 1 0 [4]
18: NEWCLOSURE R6 P0
18: CAPTURE VAL R6
18: CAPTURE VAL R5
21: RETURN R5 1
)");
}

TEST_CASE("DebugLocals2")
{
    const char* source = R"(
function foo(x, y)
    repeat
        local a, b = x, y
    until true
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0 (a): reg 2, start pc 2 line 6, no live range
local 1 (b): reg 3, start pc 2 line 6, no live range
local 2 (x): reg 0, start pc 0 line 4, end pc 2 line 6
local 3 (y): reg 1, start pc 0 line 4, end pc 2 line 6
4: MOVE R2 R0
4: MOVE R3 R1
6: RETURN R0 0
)");
}

TEST_CASE("DebugLocals3")
{
    const char* source = R"(
function foo(x, y, z, w)
    repeat
        local a, b = x, y
        do continue end
        local c, d = z, w
    until true
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0 (c): reg 6, start pc 5 line 8, no live range
local 1 (d): reg 7, start pc 5 line 8, no live range
local 2 (a): reg 4, start pc 2 line 5, end pc 4 line 6
local 3 (b): reg 5, start pc 2 line 5, end pc 4 line 6
local 4 (x): reg 0, start pc 0 line 4, end pc 5 line 8
local 5 (y): reg 1, start pc 0 line 4, end pc 5 line 8
local 6 (z): reg 2, start pc 0 line 4, end pc 5 line 8
local 7 (w): reg 3, start pc 0 line 4, end pc 5 line 8
4: MOVE R4 R0
4: MOVE R5 R1
5: RETURN R0 0
6: MOVE R6 R2
6: MOVE R7 R3
8: RETURN R0 0
)");
}

TEST_CASE("DebugLocalInlineUndoEmit")
{
    const char* source = R"(
local x = ...
local function f()
    do
        local t = math.random()
        return t
    end
end
local y = f()
return y ~= x
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    options.typeInfoLevel = 1;
    options.debugLevel = 2;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
local 0 (t): reg 2, start pc 6 line 10, no live range
local 1 (x): reg 0, start pc 2 line 3, end pc 10 line 10
local 2 (f): reg 1, start pc 3 line 5, end pc 10 line 10
local 3 (y): reg 2, start pc 6 line 10, end pc 10 line 10
R2: any from 6 to 6
R0: any from 1 to 11
R1: any from 2 to 11
R2: any from 3 to 11
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['f']
GETIMPORT R2 3 [math.random]
CALL R2 0 1
JUMPIFNOTEQ R2 R0 L0
LOADB R3 0 +1
L0: LOADB R3 1
L1: RETURN R3 1
)");
}

TEST_CASE("DebugLocalInlineUndoEmit2")
{
    const char* source = R"(
local function id(x) return x end
local _
_ = ...
local z = nil, id(_)
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(
        Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types | Luau::BytecodeBuilder::Dump_Locals | Luau::BytecodeBuilder::Dump_Lines
    );
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.optimizationLevel = 2;
    options.typeInfoLevel = 1;
    options.debugLevel = 2;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
local 0 (id): reg 0, start pc 2 line 3, end pc 5 line 6
local 1 (_): reg 1, start pc 3 line 4, end pc 5 line 6
local 2 (z): reg 2, start pc 5 line 6, end pc 5 line 6
R0: any from 1 to 6
R1: any from 2 to 6
R2: any from 4 to 6
2: DUPCLOSURE R0 K0 ['id']
3: LOADNIL R1
4: GETVARARGS R1 1
5: LOADNIL R2
6: RETURN R0 0
)");
}

TEST_CASE("DebugRemarks")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Remarks);

    uint32_t fid = bcb.beginFunction(0);

    bcb.addDebugRemark("test remark #%d", 1);
    bcb.emitABC(LOP_LOADNIL, 0, 0, 0);
    bcb.addDebugRemark("test remark #%d", 2);
    bcb.addDebugRemark("test remark #%d", 3);
    bcb.emitABC(LOP_RETURN, 0, 1, 0);

    bcb.endFunction(1, 0);

    bcb.setMainFunction(fid);
    bcb.finalize();

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
REMARK test remark #1
LOADNIL R0
REMARK test remark #2
REMARK test remark #3
RETURN R0 0
)");
}

TEST_CASE("DebugTypes")
{
    const char* source = R"(
local up: number = 2

function foo(e: vector, f: mat3, g: sequence)
    local h = e * e

    for i=1,3 do
        print(i)
    end

    print(e * f)
    print(g)
    print(h)

    up += a
    return a
end
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.vectorCtor = "vector";
    options.vectorType = "vector";

    options.typeInfoLevel = 1;

    static const char* kUserdataCompileTypes[] = {"vec2", "color", "mat3", nullptr};
    options.userdataTypes = kUserdataCompileTypes;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
R0: vector [argument]
R1: mat3 [argument]
R2: userdata [argument]
U0: number
R6: number from 1 to 10
R3: vector from 0 to 34
MUL R3 R0 R0
LOADN R6 1
LOADN R4 3
LOADN R5 1
FORNPREP R4 L1
L0: GETIMPORT R7 1 [print]
MOVE R8 R6
CALLFB R7 1 0 [0]
FORNLOOP R4 L0
L1: GETIMPORT R4 1 [print]
MUL R5 R0 R1
CALLFB R4 1 0 [1]
GETIMPORT R4 1 [print]
MOVE R5 R2
CALLFB R4 1 0 [2]
GETIMPORT R4 1 [print]
MOVE R5 R3
CALLFB R4 1 0 [3]
GETUPVAL R4 U0
GETIMPORT R5 3 [a]
ADD R4 R4 R5
SETUPVAL R4 U0
GETIMPORT R4 3 [a]
RETURN R4 1
)");
}

TEST_CASE("TableFieldTypesThroughAliasChain")
{
    ScopedFastFlag chains{FFlag::LuauCompileResolveAliasChains, true};

    auto compileTypes = [](const char* source)
    {
        Luau::BytecodeBuilder bcb;
        bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);
        bcb.setDumpSource(source);

        Luau::CompileOptions options;
        options.vectorType = "vector";
        options.typeInfoLevel = 1;

        Luau::compileOrThrow(bcb, source, options);

        return "\n" + bcb.dumpFunction(0);
    };

    // Chained alias
    CHECK_EQ(
        compileTypes(R"(
type Vertex = {pos: vector, normal: vector}
type Alias = Vertex

function foo(v: Alias)
    local p = v.pos
    return p
end
)"),
        R"(
R0: table [argument]
R1: vector from 0 to 3
GETTABLEKS R1 R0 K0 ['pos']
RETURN R1 1
)"
    );

    // Generic alias
    CHECK_EQ(
        compileTypes(R"(
type Map<K, V> = { [K]: V }
type Rec = { n: number }
type ComponentIndex = Map<string, Rec>

function foo(m: ComponentIndex, k: string)
    local r = m[k]
    return r
end
)"),
        R"(
R0: table [argument]
R1: string [argument]
R2: any from 0 to 2
GETTABLE R2 R0 R1
RETURN R2 1
)"
    );

    // Mutually recursive aliases
    CHECK_EQ(
        compileTypes(R"(
type A = B
type B = A

function foo(v: A)
    local p = v.pos
    return p
end
)"),
        R"(
R1: any from 0 to 3
GETTABLEKS R1 R0 K0 ['pos']
RETURN R1 1
)"
    );
}

TEST_CASE("CostModelRemarks")
{
    CHECK_EQ(
        compileWithRemarks(R"(
local a, b = ...

local function foo(x)
    return(math.abs(x))
end

return foo(a) + foo(assert(b))
)"),
        R"(
local a, b = ...

local function foo(x)
    -- remark: builtin math.abs/1
    return(math.abs(x))
end

-- remark: builtin assert/1
-- remark: inlining succeeded (cost 2, profit 2.50x, depth 0)
return foo(a) + foo(assert(b))
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local value = true

local function foo()
    return value
end

return foo()
)"),
        R"(
local value = true

local function foo()
    return value
end

-- remark: inlining succeeded (cost 0, profit 3.00x, depth 0)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local value = true

local function foo()
    return not value
end

return foo()
)"),
        R"(
local value = true

local function foo()
    return not value
end

-- remark: inlining succeeded (cost 0, profit 3.00x, depth 0)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local function foo()
    local s = 0
    for i = 1, 100 do s += i end
    return s
end

return foo()
)"),
        R"(
local function foo()
    local s = 0
    -- remark: loop unroll failed: too many iterations (100)
    for i = 1, 100 do s += i end
    return s
end

-- remark: inlining failed: too expensive (cost 127, profit 1.02x)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local function foo()
    local s = 0
    for i = 1, 4 * 25 do s += i end
    return s
end

return foo()
)"),
        R"(
local function foo()
    local s = 0
    -- remark: loop unroll failed: too many iterations (100)
    for i = 1, 4 * 25 do s += i end
    return s
end

-- remark: inlining failed: too expensive (cost 127, profit 1.02x)
return foo()
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local x = ...
local function test(a)
    while a < 0 do
        a += 1
    end
    for i=10,1,-1 do
        a += 1
    end
    for i in pairs({}) do
        a += 1
        if a % 2 == 0 then continue end
    end
    repeat
        a += 1
        if a % 2 == 0 then break end
    until a > 10
    return a
end
local a = test(x)
local b = test(2)
)"),
        R"(
local x = ...
local function test(a)
    while a < 0 do
        a += 1
    end
    -- remark: loop unroll succeeded (iterations 10, cost 10, profit 2.00x)
    for i=10,1,-1 do
        a += 1
    end
    -- remark: allocation: table hash 0
    for i in pairs({}) do
        a += 1
        if a % 2 == 0 then continue end
    end
    repeat
        a += 1
        if a % 2 == 0 then break end
    until a > 10
    return a
end
-- remark: inlining failed: too expensive (cost 76, profit 1.03x)
local a = test(x)
-- remark: inlining failed: too expensive (cost 73, profit 1.08x)
local b = test(2)
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local b = buffer.create(128)
local x, y, z, w, u, v = ...

local function writeMany(buf, offset, x, y, z, w, u, v)
    buffer.writef32(buf, offset, x)
    buffer.writef32(buf, offset + 4, y)
    buffer.writef32(buf, offset + 8, z)
    buffer.writef32(buf, offset + 12, w)
    buffer.writef32(buf, offset + 16, u)
    buffer.writef32(buf, offset + 20, v)
end

writeMany(b, 0, x, y, z, w, u, v)
return b
)"),
        R"(
local b = buffer.create(128)
local x, y, z, w, u, v = ...

local function writeMany(buf, offset, x, y, z, w, u, v)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset, x)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 4, y)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 8, z)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 12, w)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 16, u)
    -- remark: builtin buffer.writef32/3
    buffer.writef32(buf, offset + 20, v)
end

-- remark: inlining succeeded (cost 12, profit 1.66x, depth 0)
writeMany(b, 0, x, y, z, w, u, v)
return b
)"
    );

    CHECK_EQ(
        compileWithRemarks(R"(
local t = {}

for i=1,0 do
    t[i] = ...
end

return t
)"),
        R"(
-- remark: allocation: table hash 0
local t = {}

-- remark: loop unroll succeeded: empty loop
for i=1,0 do
    t[i] = ...
end

return t
)"
    );
}

TEST_CASE("AssignmentConflict")
{
    // assignments are left to right
    CHECK_EQ("\n" + compileFunction0("local a, b a, b = 1, 2"), R"(
LOADNIL R0
LOADNIL R1
LOADN R0 1
LOADN R1 2
RETURN R0 0
)");

    // if assignment of a local invalidates a direct register reference in later assignments, the value is assigned to a temp register first
    CHECK_EQ("\n" + compileFunction0("local a a, a[1] = 1, 2"), R"(
LOADNIL R0
LOADN R1 1
LOADN R2 2
SETTABLEN R2 R0 1
MOVE R0 R1
RETURN R0 0
)");

    // note that this doesn't happen if the local assignment happens last naturally
    CHECK_EQ("\n" + compileFunction0("local a a[1], a = 1, 2"), R"(
LOADNIL R0
LOADN R2 1
LOADN R1 2
SETTABLEN R2 R0 1
MOVE R0 R1
RETURN R0 0
)");

    // this will happen if assigned register is used in any table expression, including as an object...
    CHECK_EQ("\n" + compileFunction0("local a a, a.foo = 1, 2"), R"(
LOADNIL R0
LOADN R1 1
LOADN R2 2
SETTABLEKS R2 R0 K0 ['foo']
MOVE R0 R1
RETURN R0 0
)");

    // ... or a table index ...
    CHECK_EQ("\n" + compileFunction0("local a a, foo[a] = 1, 2"), R"(
LOADNIL R0
GETIMPORT R1 1 [foo]
LOADN R2 1
LOADN R3 2
SETTABLE R3 R1 R0
MOVE R0 R2
RETURN R0 0
)");

    // ... or both ...
    CHECK_EQ("\n" + compileFunction0("local a a, a[a] = 1, 2"), R"(
LOADNIL R0
LOADN R1 1
LOADN R2 2
SETTABLE R2 R0 R0
MOVE R0 R1
RETURN R0 0
)");

    // ... or both with two different locals ...
    CHECK_EQ("\n" + compileFunction0("local a, b a, b, a[b] = 1, 2, 3"), R"(
LOADNIL R0
LOADNIL R1
LOADN R2 1
LOADN R3 2
LOADN R4 3
SETTABLE R4 R0 R1
MOVE R0 R2
MOVE R1 R3
RETURN R0 0
)");

    // however note that if it participates in an expression on the left hand side, there's no point reassigning it since we'd compute the expr value
    // into a temp register
    CHECK_EQ("\n" + compileFunction0("local a a, foo[a + 1] = 1, 2"), R"(
LOADNIL R0
GETIMPORT R1 1 [foo]
ADDK R2 R0 K2 [1]
LOADN R0 1
LOADN R3 2
SETTABLE R3 R1 R2
RETURN R0 0
)");
}

TEST_CASE("FastcallBytecode")
{
    // direct global call
    CHECK_EQ("\n" + compileFunction0("return math.abs(-5)"), R"(
LOADN R1 -5
FASTCALL1 2 R1 L0
GETIMPORT R0 2 [math.abs]
CALL R0 1 -1
L0: RETURN R0 -1
)");

    // call through a local variable
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs return abs(-5)"), R"(
GETIMPORT R0 2 [math.abs]
LOADN R2 -5
FASTCALL1 2 R2 L0
MOVE R1 R0
CALL R1 1 -1
L0: RETURN R1 -1
)");

    // call through an upvalue
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs function foo() return abs(-5) end return foo()"), R"(
LOADN R1 -5
FASTCALL1 2 R1 L0
GETUPVAL R0 U0
CALL R0 1 -1
L0: RETURN R0 -1
)");

    // mutating the global in the script breaks the optimization
    CHECK_EQ("\n" + compileFunction0("math = {} return math.abs(-5)"), R"(
NEWTABLE R0 0 0
SETGLOBAL R0 K0 ['math']
GETGLOBAL R0 K0 ['math']
GETTABLEKS R0 R0 K1 ['abs']
LOADN R1 -5
CALL R0 1 -1
RETURN R0 -1
)");

    // mutating the local in the script breaks the optimization
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs abs = nil return abs(-5)"), R"(
GETIMPORT R0 2 [math.abs]
LOADNIL R0
MOVE R1 R0
LOADN R2 -5
CALL R1 1 -1
RETURN R1 -1
)");

    // mutating the global in the script breaks the optimization, even if you do this after computing the local (for simplicity)
    CHECK_EQ("\n" + compileFunction0("local abs = math.abs math = {} return abs(-5)"), R"(
GETGLOBAL R0 K0 ['math']
GETTABLEKS R0 R0 K1 ['abs']
NEWTABLE R1 0 0
SETGLOBAL R1 K0 ['math']
MOVE R1 R0
LOADN R2 -5
CALL R1 1 -1
RETURN R1 -1
)");
}

TEST_CASE("Fastcall3")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b, c = ...
return math.min(a, b, c) + math.clamp(a, b, c)
)"),
        R"(
GETVARARGS R0 3
FASTCALL3 19 R0 R1 R2 L0
MOVE R5 R0
MOVE R6 R1
MOVE R7 R2
GETIMPORT R4 2 [math.min]
CALL R4 3 1
L0: FASTCALL3 46 R0 R1 R2 L1
MOVE R6 R0
MOVE R7 R1
MOVE R8 R2
GETIMPORT R5 4 [math.clamp]
CALL R5 3 1
L1: ADD R3 R4 R5
RETURN R3 1
)"
    );
}

TEST_CASE("FastcallSelect")
{
    // select(_, ...) compiles to a builtin call
    CHECK_EQ("\n" + compileFunction0("return (select('#', ...))"), R"(
LOADK R1 K0 ['#']
FASTCALL1 57 R1 L0
GETIMPORT R0 2 [select]
GETVARARGS R2 -1
CALL R0 -1 1
L0: RETURN R0 1
)");

    // more complex example: select inside a for loop bound + select from a iterator
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local sum = 0
for i=1, select('#', ...) do
    sum += select(i, ...)
end
return sum
)"),
        R"(
LOADN R0 0
LOADN R3 1
LOADK R5 K0 ['#']
FASTCALL1 57 R5 L0
GETIMPORT R4 2 [select]
GETVARARGS R6 -1
CALL R4 -1 1
L0: MOVE R1 R4
LOADN R2 1
FORNPREP R1 L3
L1: FASTCALL1 57 R3 L2
GETIMPORT R4 2 [select]
MOVE R5 R3
GETVARARGS R6 -1
CALL R4 -1 1
L2: ADD R0 R0 R4
FORNLOOP R1 L1
L3: RETURN R0 1
)"
    );

    // currently we assume a single value return to avoid dealing with stack resizing
    CHECK_EQ("\n" + compileFunction0("return select('#', ...)"), R"(
GETIMPORT R0 1 [select]
LOADK R1 K2 ['#']
GETVARARGS R2 -1
CALL R0 -1 -1
RETURN R0 -1
)");

    // note that select with a non-variadic second argument doesn't get optimized
    CHECK_EQ("\n" + compileFunction0("return select('#')"), R"(
GETIMPORT R0 1 [select]
LOADK R1 K2 ['#']
CALL R0 1 -1
RETURN R0 -1
)");

    // note that select with a non-variadic second argument doesn't get optimized
    CHECK_EQ("\n" + compileFunction0("return select('#', foo())"), R"(
GETIMPORT R0 1 [select]
LOADK R1 K2 ['#']
GETIMPORT R2 4 [foo]
CALL R2 0 -1
CALL R0 -1 -1
RETURN R0 -1
)");
}

TEST_CASE("LotsOfParameters")
{
    const char* source = R"(
select("#",1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1)
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 265 registers: exceeded limit 255");
    }
}

TEST_CASE("LotsOfIndexers")
{
    const char* source = R"(
function u(t)for t in s(t[l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l][l],l)do end
end
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 1 registers: exceeded limit 255");
    }
}

TEST_CASE("LotsOfAssignments1")
{
    const char* source = R"(
g01,g02,g03,g04,g05,g06,g07,g08,g09,g0a,g0b,g0c,g0d,g0e,g0f,g10,g11,g12,g13,g14,g15,g16,g17,g18,g19,g1a,g1b,g1c,g1d,g1e,g1f,g20,g21,g22,g23,g24,g25,g26,g27,g28,g29,g2a,g2b,g2c,g2d,g2e,g2f,g30,g31,g32,g33,g34,g35,g36,g37,g38,g39,g3a,g3b,g3c,g3d,g3e,g3f,g40,g41,g42,g43,g44,g45,g46,g47,g48,g49,g4a,g4b,g4c,g4d,g4e,g4f,g50,g51,g52,g53,g54,g55,g56,g57,g58,g59,g5a,g5b,g5c,g5d,g5e,g5f,g60,g61,g62,g63,g64,g65,g66,g67,g68,g69,g6a,g6b,g6c,g6d,g6e,g6f,g70,g71,g72,g73,g74,g75,g76,g77,g78,g79,g7a,g7b,g7c,g7d,g7e,g7f,g80,g81,g82,g83,g84,g85,g86,g87,g88,g89,g8a,g8b,g8c,g8d,g8e,g8f,g90,g91,g92,g93,g94,g95,g96,g97,g98,g99,g9a,g9b,g9c,g9d,g9e,g9f,ga0,ga1,ga2,ga3,ga4,ga5,ga6,ga7,ga8,ga9,gaa,gab,gac,gad,gae,gaf,gb0,gb1,gb2,gb3,gb4,gb5,gb6,gb7,gb8,gb9,gba,gbb,gbc,gbd,gbe,gbf,gc0,gc1,gc2,gc3,gc4,gc5,gc6,gc7,gc8,gc9,gca,gcb,gcc,gcd,gce,gcf,gd0,gd1,gd2,gd3,gd4,gd5,gd6,gd7,gd8,gd9,gda,gdb,gdc,gdd,gde,gdf,ge0,ge1,ge2,ge3,ge4,ge5,ge6,ge7,ge8,ge9,gea,geb,gec,ged,gee,gef,gf0,gf1,gf2,gf3,gf4,gf5,gf6,gf7,gf8,gf9,gfa,gfb,gfc,gfd,gfe,gff = (function() return 1 end)()
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Exceeded result count limit; simplify the code to compile");
    }
}

TEST_CASE("LotsOfAssignments2")
{
    const char* source = R"(
g01,g02,g03,g04,g05,g06,g07,g08,g09,g0a,g0b,g0c,g0d,g0e,g0f,g10,g11,g12,g13,g14,g15,g16,g17,g18,g19,g1a,g1b,g1c,g1d,g1e,g1f,g20,g21,g22,g23,g24,g25,g26,g27,g28,g29,g2a,g2b,g2c,g2d,g2e,g2f,g30,g31,g32,g33,g34,g35,g36,g37,g38,g39,g3a,g3b,g3c,g3d,g3e,g3f,g40,g41,g42,g43,g44,g45,g46,g47,g48,g49,g4a,g4b,g4c,g4d,g4e,g4f,g50,g51,g52,g53,g54,g55,g56,g57,g58,g59,g5a,g5b,g5c,g5d,g5e,g5f,g60,g61,g62,g63,g64,g65,g66,g67,g68,g69,g6a,g6b,g6c,g6d,g6e,g6f,g70,g71,g72,g73,g74,g75,g76,g77,g78,g79,g7a,g7b,g7c,g7d,g7e,g7f,g80,g81,g82,g83,g84,g85,g86,g87,g88,g89,g8a,g8b,g8c,g8d,g8e,g8f,g90,g91,g92,g93,g94,g95,g96,g97,g98,g99,g9a,g9b,g9c,g9d,g9e,g9f,ga0,ga1,ga2,ga3,ga4,ga5,ga6,ga7,ga8,ga9,gaa,gab,gac,gad,gae,gaf,gb0,gb1,gb2,gb3,gb4,gb5,gb6,gb7,gb8,gb9,gba,gbb,gbc,gbd,gbe,gbf,gc0,gc1,gc2,gc3,gc4,gc5,gc6,gc7,gc8,gc9,gca,gcb,gcc,gcd,gce,gcf,gd0,gd1,gd2,gd3,gd4,gd5,gd6,gd7,gd8,gd9,gda,gdb,gdc,gdd,gde,gdf,ge0,ge1,ge2,ge3,ge4,ge5,ge6,ge7,ge8,ge9,gea,geb,gec,ged,gee,gef,gf0,gf1,gf2,gf3,gf4,gf5,gf6,gf7,gf8,gf9,gfa,gfb,gfc,gfd,gfe,gff,g00 = ...
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 256 registers: exceeded limit 255");
    }
}

TEST_CASE("LotsOfReturns")
{
    const char* source = R"(
return 0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4,5,6,7,8,9,0,1,2,3,4
)";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        CHECK(!"Expected exception");
    }
    catch (std::exception& e)
    {
        CHECK_EQ(std::string(e.what()), "Exceeded return count limit; simplify the code to compile");
    }
}

TEST_CASE("AsConstant")
{
    const char* source = R"(
--!strict
return (1 + 2) :: number
)";

    Luau::CompileOptions options;
    Luau::ParseOptions parseOptions;

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, source, options, parseOptions);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADN R0 3
RETURN R0 1
)");
}

TEST_CASE("PreserveNegZero")
{
    CHECK_EQ("\n" + compileFunction0("return 0"), R"(
LOADN R0 0
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("return -0"), R"(
LOADK R0 K0 [-0]
RETURN R0 1
)");
}

TEST_CASE("CaptureImmutable")
{
    // capture argument: note capture by value
    CHECK_EQ("\n" + compileFunction("function foo(a, b) return function() return a end end", 1), R"(
NEWCLOSURE R2 P0
CAPTURE VAL R0
RETURN R2 1
)");

    // capture mutable argument: note capture by reference + close
    CHECK_EQ("\n" + compileFunction("function foo(a, b) a = 1 return function() return a end end", 1), R"(
LOADN R0 1
NEWCLOSURE R2 P0
CAPTURE REF R0
CLOSEUPVALS R0
RETURN R2 1
)");

    // capture two arguments, one mutable, one immutable
    CHECK_EQ("\n" + compileFunction("function foo(a, b) a = 1 return function() return a + b end end", 1), R"(
LOADN R0 1
NEWCLOSURE R2 P0
CAPTURE REF R0
CAPTURE VAL R1
CLOSEUPVALS R0
RETURN R2 1
)");

    // capture self
    CHECK_EQ("\n" + compileFunction("function bar:foo(a, b) return function() return self end end", 1), R"(
NEWCLOSURE R3 P0
CAPTURE VAL R0
RETURN R3 1
)");

    // capture mutable self (who mutates self?!?)
    CHECK_EQ("\n" + compileFunction("function bar:foo(a, b) self = 42 return function() return self end end", 1), R"(
LOADN R0 42
NEWCLOSURE R3 P0
CAPTURE REF R0
CLOSEUPVALS R0
RETURN R3 1
)");

    // capture upvalue: one mutable, one immutable
    CHECK_EQ("\n" + compileFunction("local a, b = math.rand() a = 42 function foo() return function() return a + b end end", 1), R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
CAPTURE UPVAL U1
RETURN R0 1
)");

    // recursive capture
    CHECK_EQ("\n" + compileFunction("local function foo() return foo() end", 1), R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE VAL R0
RETURN R0 0
)");

    // multi-level recursive capture
    CHECK_EQ("\n" + compileFunction("local function foo() return function() return foo() end end", 1), R"(
DUPCLOSURE R0 K0 []
CAPTURE UPVAL U0
RETURN R0 1
)");

    // multi-level recursive capture where function isn't top-level
    // note: this should probably be optimized to DUPCLOSURE but doing that requires a different upval tracking flow in the compiler
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    local function bar()
        return function() return bar() end
    end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // capture mutated table
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    local t = {}
    t[1] = 42
    return function() return t end
end
)",
                   1
               ),
        R"(
NEWTABLE R0 0 1
LOADN R1 42
SETTABLEN R1 R0 1
NEWCLOSURE R1 P0
CAPTURE VAL R0
RETURN R1 1
)"
    );
}

TEST_CASE("OutOfLocals")
{
    std::string source;

    for (int i = 0; i < 200; ++i)
        formatAppend(source, "local foo%d = ... * %d\n", i, i);

    source += "local bar = ...\n";

    for (int i = 0; i < 200; ++i)
        formatAppend(source, "foo%d += 1\n", i);

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 201);
        CHECK_EQ(std::string(e.what()), "Out of local registers when trying to allocate bar: exceeded limit 200");
    }
}

TEST_CASE("NoLimitOnReusedLocals")
{
    std::string source;

    for (int i = 0; i < 1000; ++i)
        formatAppend(source, "local foo%d = ... * %d\n", i, i);

    source += "local bar = ...\n";

    Luau::BytecodeBuilder bcb;
    Luau::compileOrThrow(bcb, source);
    CHECK(!bcb.getBytecode().empty());
}

TEST_CASE("OutOfUpvalues")
{
    std::string source;

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "local foo%d\n", i);
        formatAppend(source, "foo%d = 42\n", i);
    }

    source += "function foo()\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "local bar%d\n", i);
        formatAppend(source, "bar%d = 42\n", i);
    }

    source += "function bar()\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "print(foo%d, bar%d)\n", i, i);
    }

    source += "end\nend\n";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 201);
        CHECK_EQ(std::string(e.what()), "Out of upvalue registers when trying to allocate foo100: exceeded limit 200");
    }
}

TEST_CASE("OutOfRegisters")
{
    std::string source;

    source += "print(\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "%d,\n", i);
    }

    source += "table.pack(\n";

    for (int i = 0; i < 150; ++i)
    {
        formatAppend(source, "%d,\n", i);
    }

    source += "42))\n";

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 152);
        CHECK_EQ(std::string(e.what()), "Out of registers when trying to allocate 152 registers: exceeded limit 255");
    }
}

TEST_CASE("FastCallImportFallback")
{
    std::string source = "local t = {}\n";

    // we need to exhaust the 10-bit constant space to block GETIMPORT from being emitted
    for (int i = 1; i <= 1024; ++i)
    {
        formatAppend(source, "t[%d] = \"%d\"\n", i, i);
    }

    source += "return math.abs(-1)\n";

    std::string code = compileFunction0(source.c_str());

    std::vector<std::string_view> insns = Luau::split(code, '\n');

    std::string fragment;
    for (size_t i = 9; i > 1; --i)
    {
        fragment += std::string(insns[insns.size() - i]);
        fragment += "\n";
    }

    // note: it's important that GETGLOBAL below doesn't overwrite R2 or any register after
    CHECK_EQ("\n" + fragment, R"(
LOADN R1 1024
LOADK R2 K1023 ['1024']
SETTABLE R2 R0 R1
LOADN R2 -1
FASTCALL1 2 R2 L0
GETGLOBAL R1 K1024 ['math']
GETTABLEKS R1 R1 K1025 ['abs']
CALL R1 1 -1
)");
}

TEST_CASE("FastCallUpvalueFallback")
{
    // note: it's important that GETUPVAL below doesn't overwrite R2 or any register after
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local string = string

local function foo(t)
    return string.char(table.unpack(t))
end
)",
                   0,
                   2
               ),
        R"(
FASTCALL1 53 R0 L0
MOVE R3 R0
GETIMPORT R2 2 [table.unpack]
CALL R2 1 -1
L0: FASTCALL 42 L1
GETUPVAL R1 U0
GETTABLEKS R1 R1 K3 ['char']
CALL R1 -1 1
L1: RETURN R1 1
)"
    );
}

TEST_CASE("CompoundAssignment")
{
    // globals vs constants
    CHECK_EQ("\n" + compileFunction0("a += 1"), R"(
GETGLOBAL R0 K0 ['a']
ADDK R0 R0 K1 [1]
SETGLOBAL R0 K0 ['a']
RETURN R0 0
)");

    // globals vs expressions
    CHECK_EQ("\n" + compileFunction0("a -= a"), R"(
GETGLOBAL R0 K0 ['a']
GETGLOBAL R1 K0 ['a']
SUB R0 R0 R1
SETGLOBAL R0 K0 ['a']
RETURN R0 0
)");

    // locals vs constants
    CHECK_EQ("\n" + compileFunction0("local a = 1 a *= 2"), R"(
LOADN R0 1
MULK R0 R0 K0 [2]
RETURN R0 0
)");

    // locals vs locals
    CHECK_EQ("\n" + compileFunction0("local a = 1 a /= a"), R"(
LOADN R0 1
DIV R0 R0 R0
RETURN R0 0
)");

    // locals vs expressions
    CHECK_EQ("\n" + compileFunction0("local a = 1 a /= a + 1"), R"(
LOADN R0 1
ADDK R1 R0 K0 [1]
DIV R0 R0 R1
RETURN R0 0
)");

    // upvalues
    CHECK_EQ("\n" + compileFunction0("local a = 1 function foo() a += 4 end"), R"(
GETUPVAL R0 U0
ADDK R0 R0 K0 [4]
SETUPVAL R0 U0
RETURN R0 0
)");

    // table variants (indexed by string, number, variable)
    CHECK_EQ("\n" + compileFunction0("local a = {} a.foo += 5"), R"(
NEWTABLE R0 0 0
GETTABLEKS R1 R0 K0 ['foo']
ADDK R1 R1 K1 [5]
SETTABLEKS R1 R0 K0 ['foo']
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = {} a[1] += 5"), R"(
NEWTABLE R0 0 0
GETTABLEN R1 R0 1
ADDK R1 R1 K0 [5]
SETTABLEN R1 R0 1
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = {} a[a] += 5"), R"(
NEWTABLE R0 0 0
GETTABLE R1 R0 R0
ADDK R1 R1 K0 [5]
SETTABLE R1 R0 R0
RETURN R0 0
)");

    // left hand side is evaluated once
    CHECK_EQ("\n" + compileFunction0("foo()[bar()] += 5"), R"(
GETIMPORT R0 1 [foo]
CALL R0 0 1
GETIMPORT R1 3 [bar]
CALL R1 0 1
GETTABLE R2 R0 R1
ADDK R2 R2 K4 [5]
SETTABLE R2 R0 R1
RETURN R0 0
)");
}

TEST_CASE("CompoundAssignmentConcat")
{
    // basic concat
    CHECK_EQ("\n" + compileFunction0("local a = '' a ..= 'a'"), R"(
LOADK R0 K0 ['']
MOVE R1 R0
LOADK R2 K1 ['a']
CONCAT R0 R1 R2
RETURN R0 0
)");

    // concat chains
    CHECK_EQ("\n" + compileFunction0("local a = '' a ..= 'a' .. 'b'"), R"(
LOADK R0 K0 ['']
MOVE R1 R0
LOADK R2 K1 ['a']
LOADK R3 K2 ['b']
CONCAT R0 R1 R3
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = '' a ..= 'a' .. 'b' .. 'c'"), R"(
LOADK R0 K0 ['']
MOVE R1 R0
LOADK R2 K1 ['a']
LOADK R3 K2 ['b']
LOADK R4 K3 ['c']
CONCAT R0 R1 R4
RETURN R0 0
)");

    // concat on non-local
    CHECK_EQ("\n" + compileFunction0("_VERSION ..= 'a' .. 'b'"), R"(
GETGLOBAL R1 K0 ['_VERSION']
LOADK R2 K1 ['a']
LOADK R3 K2 ['b']
CONCAT R0 R1 R3
SETGLOBAL R0 K0 ['_VERSION']
RETURN R0 0
)");
}

TEST_CASE("JumpTrampoline")
{
    std::string source;
    source += "local sum: number = 0\n";
    source += "for i=1,3 do\n";
    for (int i = 0; i < 10000; ++i)
    {
        source += "sum = sum + i\n";
        source += "if sum > 150000 then break end\n";
    }
    source += "end\n";
    source += "return sum\n";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Locals | Luau::BytecodeBuilder::Dump_Types);

    Luau::CompileOptions options;
    options.debugLevel = 2;
    options.typeInfoLevel = 1;
    Luau::compileOrThrow(bcb, source, options);

    std::stringstream bcs(bcb.dumpFunction(0));

    std::vector<std::string> insns;
    std::string insn;
    while ((std::getline)(bcs, insn))
        insns.push_back(insn);

    // FORNPREP and early JUMPs (break) need to go through a trampoline
    std::string head;
    for (size_t i = 0; i < 20; ++i)
        head += insns[i] + "\n";

    CHECK_EQ("\n" + head, R"(
local 0 (i): reg 3, start pc 8 line 3, end pc 54547 line 20002
local 1 (sum): reg 0, start pc 2 line 2, end pc 54551 line 20004
R3: number from 2 to 54548
R0: number from 1 to 54552
LOADN R0 0
LOADN R3 1
LOADN R1 3
LOADN R2 1
JUMP L1
L0: JUMPX L14545
L1: FORNPREP R1 L0
L2: ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMP L4
L3: JUMPX L14545
L4: JUMPIFLT R4 R0 L3
ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMP L6
L5: JUMPX L14545
)");

    // FORNLOOP has to go through a trampoline since the jump is back to the beginning of the function
    // however, late JUMPs (break) don't need a trampoline since the loop end is really close by
    std::string tail;
    for (size_t i = 44543; i < insns.size(); ++i)
        tail += insns[i] + "\n";

    CHECK_EQ("\n" + tail, R"(
LOADK R4 K0 [150000]
JUMPIFLT R4 R0 L14545
ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMPIFLT R4 R0 L14545
ADD R0 R0 R3
LOADK R4 K0 [150000]
JUMPIFLT R4 R0 L14545
JUMP L14544
L14543: JUMPX L2
L14544: FORNLOOP R1 L14543
L14545: RETURN R0 1
)");
}

TEST_CASE("CompileBytecode")
{
    // This is a coverage test, it just exercises bytecode dumping for correct and malformed code
    Luau::compile("return 5");
    Luau::compile("this is not valid lua, right?");
}

TEST_CASE("NestedNamecall")
{

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
return obj:Method(1):Method(2):Method(3)
)"),
        R"(
GETVARARGS R0 1
LOADN R3 1
NAMECALL R1 R0 K0 ['Method']
CALL R1 2 1
LOADN R3 2
NAMECALL R1 R1 K0 ['Method']
CALL R1 2 1
LOADN R3 3
NAMECALL R1 R1 K0 ['Method']
CALL R1 2 -1
RETURN R1 -1
)"
    );
}

TEST_CASE("ElideLocals")
{
    // simple local elision: all locals are constant
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b = 1, 2
return a + b
)"),
        R"(
LOADN R0 3
RETURN R0 1
)"
    );

    // side effecting expressions block local elision
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = g()
return a
)"),
        R"(
GETIMPORT R0 1 [g]
CALL R0 0 1
RETURN R0 1
)"
    );

    // ... even if they are not used
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = 1, g()
return a
)"),
        R"(
LOADN R0 1
GETIMPORT R1 1 [g]
CALL R1 0 1
RETURN R0 1
)"
    );
}

TEST_CASE("ConstantJumpCompare")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = obj == 1
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKN R0 K0 L0 [1]
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = 1 == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKN R0 K0 L0 [1]
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = "Hello, Sailor!" == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKS R0 K0 L0 ['Hello, Sailor!']
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = nil == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKNIL R0 L0
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = true == obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKB R0 1 L0
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = nil ~= obj
)"),
        R"(
GETVARARGS R0 1
JUMPXEQKNIL R0 L0 NOT
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );

    // table literals should not generate IFEQK variants
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local obj = ...
local b = obj == {}
)"),
        R"(
GETVARARGS R0 1
NEWTABLE R2 0 0
JUMPIFEQ R0 R2 L0
LOADB R1 0 +1
L0: LOADB R1 1
L1: RETURN R0 0
)"
    );
}

TEST_CASE("TableConstantStringIndex")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 2 }
return t['a']
)"),
        R"(
DUPTABLE R0 2
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
t['a'] = 2
)"),
        R"(
NEWTABLE R0 0 0
LOADN R1 2
SETTABLEKS R1 R0 K0 ['a']
RETURN R0 0
)"
    );
}

TEST_CASE("DuptableNoConstantPack")
{
    // function has duplicate keys that are not constant fold-able
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { a = 2, a = function() end, a = 3 }
return t['a']
)",
                   1
               ),
        R"(
DUPTABLE R0 3
LOADN R1 2
SETTABLEKS R1 R0 K0 ['a']
DUPCLOSURE R1 K4 ['a']
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 3
SETTABLEKS R1 R0 K0 ['a']
GETTABLEKS R1 R0 K0 ['a']
RETURN R1 1
)"
    );
}

TEST_CASE("Coverage")
{
    // basic statement coverage
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
print(1)
print(2)
)",
                   1
               ),
        R"(
2: COVERAGE
2: GETIMPORT R0 1 [print]
2: LOADN R1 1
2: CALL R0 1 0
3: COVERAGE
3: GETIMPORT R0 1 [print]
3: LOADN R1 2
3: CALL R0 1 0
4: RETURN R0 0
)"
    );

    // branching
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
if x then
    print(1)
else
    print(2)
end
)",
                   1
               ),
        R"(
2: COVERAGE
2: GETIMPORT R0 1 [x]
2: JUMPIFNOT R0 L0
3: COVERAGE
3: GETIMPORT R0 3 [print]
3: LOADN R1 1
3: CALL R0 1 0
3: RETURN R0 0
5: L0: COVERAGE
5: GETIMPORT R0 3 [print]
5: LOADN R1 2
5: CALL R0 1 0
7: RETURN R0 0
)"
    );

    // branching with comments
    // note that commented lines don't have COVERAGE insns!
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
if x then
    -- first
    print(1)
else
    -- second
    print(2)
end
)",
                   1
               ),
        R"(
2: COVERAGE
2: GETIMPORT R0 1 [x]
2: JUMPIFNOT R0 L0
4: COVERAGE
4: GETIMPORT R0 3 [print]
4: LOADN R1 1
4: CALL R0 1 0
4: RETURN R0 0
7: L0: COVERAGE
7: GETIMPORT R0 3 [print]
7: LOADN R1 2
7: CALL R0 1 0
9: RETURN R0 0
)"
    );

    // expression coverage for table literals
    // note: duplicate COVERAGE instructions are there since we don't deduplicate expr/stat
    CHECK_EQ(
        "\n" + compileFunction0Coverage(
                   R"(
local c = ...
local t = {
    a = 1,
    b = 2,
    c = c
}
)",
                   2
               ),
        R"(
2: COVERAGE
2: COVERAGE
2: GETVARARGS R0 1
3: COVERAGE
3: COVERAGE
3: DUPTABLE R1 5
6: COVERAGE
6: SETTABLEKS R0 R1 K4 ['c']
8: RETURN R0 0
)"
    );
}

TEST_CASE("ConstantClosure")
{
    // closures without upvalues are created when bytecode is loaded
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return function() end
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 []
RETURN R0 1
)"
    );

    // they can access globals just fine
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return function() print("hi") end
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 []
RETURN R0 1
)"
    );

    // if they need upvalues, we can't create them before running the code (but see SharedClosure test)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test()
    local print = print
    return function() print("hi") end
end
)",
                   1
               ),
        R"(
GETIMPORT R0 1 [print]
NEWCLOSURE R1 P0
CAPTURE VAL R0
RETURN R1 1
)"
    );

    // if they don't need upvalues but we sense that environment may be modified, we disable this to avoid fenv-related identity confusion
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
setfenv(1, {})
return function() print("hi") end
)",
                   1
               ),
        R"(
GETIMPORT R0 1 [setfenv]
LOADN R1 1
NEWTABLE R2 0 0
CALL R0 2 0
NEWCLOSURE R0 P0
RETURN R0 1
)"
    );

    // note that fenv analysis isn't flow-sensitive right now, which is sort of a feature
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
if false then setfenv(1, {}) end
return function() print("hi") end
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
RETURN R0 1
)"
    );
}

TEST_CASE("SharedClosure")
{
    // closures can be shared even if functions refer to upvalues, as long as upvalues are top-level
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local val = ...

local function foo()
    return function() return val end
end
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 []
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // ... as long as the values aren't mutated.
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local val = ...

local function foo()
    return function() return val end
end

val = 5
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // making the upvalue non-toplevel disables the optimization since it's likely that it will change
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(val)
    return function() return val end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R1 P0
CAPTURE VAL R0
RETURN R1 1
)"
    );

    // the upvalue analysis is transitive through local functions, which allows for code reuse to not defeat the optimization
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local val = ...

local function foo()
    local function bar()
        return val
    end

    return function() return bar() end
end
)",
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['bar']
CAPTURE UPVAL U0
DUPCLOSURE R1 K1 []
CAPTURE VAL R0
RETURN R1 1
)"
    );

    // as such, if the upvalue that we reach transitively isn't top-level we fall back to newclosure
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(val)
    local function bar()
        return val
    end

    return function() return bar() end
end
)",
                   2
               ),
        R"(
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLOSURE R2 P1
CAPTURE VAL R1
RETURN R2 1
)"
    );

    // we also allow recursive function captures to share the object, even when it's not top-level
    CHECK_EQ("\n" + compileFunction("function test() local function foo() return foo() end end", 1), R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE VAL R0
RETURN R0 0
)");

    // multi-level recursive capture where function isn't top-level fails however.
    // note: this should probably be optimized to DUPCLOSURE but doing that requires a different upval tracking flow in the compiler
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    local function bar()
        return function() return bar() end
    end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R0 P0
CAPTURE UPVAL U0
RETURN R0 1
)"
    );

    // top level upvalues inside loops should not be shared -- note that the bytecode below only uses NEWCLOSURE
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,10 do
    print(function() return i end)
end

for k,v in pairs(...) do
    print(function() return k end)
end

for i=1,10 do
    local j = i
    print(function() return j end)
end
)",
                   3
               ),
        R"(
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L1
L0: GETIMPORT R3 1 [print]
NEWCLOSURE R4 P0
CAPTURE VAL R2
CALL R3 1 0
FORNLOOP R0 L0
L1: GETIMPORT R0 3 [pairs]
GETVARARGS R1 -1
CALL R0 -1 3
FORGPREP_NEXT R0 L3
L2: GETIMPORT R5 1 [print]
NEWCLOSURE R6 P1
CAPTURE VAL R3
CALL R5 1 0
L3: FORGLOOP R0 L2 2
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L5
L4: GETIMPORT R3 1 [print]
NEWCLOSURE R4 P2
CAPTURE VAL R2
CALL R3 1 0
FORNLOOP R0 L4
L5: RETURN R0 0
)"
    );
}

TEST_CASE("MutableGlobals")
{
    const char* source = R"(
print()
Game.print()
Workspace.print()
_G.print()
game.print()
plugin.print()
script.print()
shared.print()
workspace.print()
)";

    // Check Roblox globals are no longer here
    CHECK_EQ("\n" + compileFunction0(source), R"(
GETIMPORT R0 1 [print]
CALL R0 0 0
GETIMPORT R0 3 [Game.print]
CALL R0 0 0
GETIMPORT R0 5 [Workspace.print]
CALL R0 0 0
GETIMPORT R0 7 [_G]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 9 [game.print]
CALL R0 0 0
GETIMPORT R0 11 [plugin.print]
CALL R0 0 0
GETIMPORT R0 13 [script.print]
CALL R0 0 0
GETIMPORT R0 15 [shared.print]
CALL R0 0 0
GETIMPORT R0 17 [workspace.print]
CALL R0 0 0
RETURN R0 0
)");

    // Check we can add them back
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    const char* mutableGlobals[] = {"Game", "Workspace", "game", "plugin", "script", "shared", "workspace", NULL};
    options.mutableGlobals = mutableGlobals;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETIMPORT R0 1 [print]
CALL R0 0 0
GETIMPORT R0 3 [Game]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 5 [Workspace]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 7 [_G]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 9 [game]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 11 [plugin]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 13 [script]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 15 [shared]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
GETIMPORT R0 17 [workspace]
GETTABLEKS R0 R0 K0 ['print']
CALL R0 0 0
RETURN R0 0
)");
}

TEST_CASE("ConstantsNoFolding")
{
    const char* source = "return nil, true, 42, 'hello'";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.optimizationLevel = 0;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADNIL R0
LOADB R1 1
LOADK R2 K0 [42]
LOADK R3 K1 ['hello']
RETURN R0 4
)");
}

TEST_CASE("VectorFastCall")
{
    const char* source = "return Vector3.new(1, 2, 3)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
LOADN R1 1
LOADN R2 2
LOADN R3 3
FASTCALL 54 L0
GETIMPORT R0 2 [Vector3.new]
CALL R0 3 -1
L0: RETURN R0 -1
)");
}

TEST_CASE("VectorFastCall3")
{
    const char* source = R"(
local a, b, c = ...
return Vector3.new(a, b, c)
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.vectorLib = "Vector3";
    options.vectorCtor = "new";
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETVARARGS R0 3
FASTCALL3 54 R0 R1 R2 L0
MOVE R4 R0
MOVE R5 R1
MOVE R6 R2
GETIMPORT R3 2 [Vector3.new]
CALL R3 3 -1
L0: RETURN R3 -1
)");
}

TEST_CASE("VectorConstants")
{
    CHECK_EQ("\n" + compileFunction("return vector.create(1, 2)", 0, 2, 0), R"(
LOADK R0 K0 [1, 2, 0]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("return vector.create(1, 2, 3)", 0, 2, 0), R"(
LOADK R0 K0 [1, 2, 3]
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction("print(vector.create(1, 2, 3))", 0, 2, 0), R"(
GETIMPORT R0 1 [print]
LOADK R1 K2 [1, 2, 3]
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction("print(vector.create(1, 2, 3, 4))", 0, 2, 0), R"(
GETIMPORT R0 1 [print]
LOADK R1 K2 [1, 2, 3, 4]
CALL R0 1 0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction("return vector.create(0, 0, 0), vector.create(-0, 0, 0)", 0, 2, 0), R"(
LOADK R0 K0 [0, 0, 0]
LOADK R1 K1 [-0, 0, 0]
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("return type(vector.create(0, 0, 0))", 0, 2, 0), R"(
LOADK R0 K0 ['vector']
RETURN R0 1
)");

    // test legacy constructor
    CHECK_EQ("\n" + compileFunction("return Vector3.new(1, 2, 3)", 0, 2, 0), R"(
LOADK R0 K0 [1, 2, 3]
RETURN R0 1
)");
}

TEST_CASE("VectorConstantFields")
{
    CHECK_EQ("\n" + compileFunction("return vector.one, vector.zero", 0, 2), R"(
LOADK R0 K0 [1, 1, 1]
LOADK R1 K1 [0, 0, 0]
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("return Vector3.one, Vector3.xAxis", 0, 2, 0), R"(
LOADK R0 K0 [1, 1, 1]
LOADK R1 K1 [1, 0, 0]
RETURN R0 2
)");

    CHECK_EQ("\n" + compileFunction("return vector.one == vector.create(1, 1, 1)", 0, 2), R"(
LOADB R0 1
RETURN R0 1
)");
}

TEST_CASE("CustomConstantFields")
{
    CHECK_EQ("\n" + compileFunction("return test.some_nil, test.some_boolean, test.some_number, test.some_string", 0, 2), R"(
LOADNIL R0
LOADB R1 1
LOADK R2 K0 [4.75]
LOADK R3 K1 ['test']
RETURN R0 4
)");
}

TEST_CASE("TypeAssertion")
{
    // validate that type assertions work with the compiler and that the code inside type assertion isn't evaluated
    CHECK_EQ(
        "\n" + compileFunction0(R"(
print(foo() :: typeof(error("compile time")))
)"),
        R"(
GETIMPORT R0 1 [print]
GETIMPORT R1 3 [foo]
CALL R1 0 1
CALL R0 1 0
RETURN R0 0
)"
    );

    // note that above, foo() is treated as single-arg function; removing type assertion changes the bytecode
    CHECK_EQ(
        "\n" + compileFunction0(R"(
print(foo())
)"),
        R"(
GETIMPORT R0 1 [print]
GETIMPORT R1 3 [foo]
CALL R1 0 -1
CALL R0 -1 0
RETURN R0 0
)"
    );
}

TEST_CASE("Arithmetics")
{
    // basic arithmetic codegen with non-constants
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b = ...
return a + b, a - b, a / b, a * b, a % b, a ^ b
)"),
        R"(
GETVARARGS R0 2
ADD R2 R0 R1
SUB R3 R0 R1
DIV R4 R0 R1
MUL R5 R0 R1
MOD R6 R0 R1
POW R7 R0 R1
RETURN R2 6
)"
    );

    // basic arithmetic codegen with constants on the right side
    // note that we don't simplify these expressions as we don't know the type of a
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a = ...
return a + 1, a - 1, a / 1, a * 1, a % 1, a ^ 1
)"),
        R"(
GETVARARGS R0 1
ADDK R1 R0 K0 [1]
SUBK R2 R0 K0 [1]
DIVK R3 R0 K0 [1]
MULK R4 R0 K0 [1]
MODK R5 R0 K0 [1]
POWK R6 R0 K0 [1]
RETURN R1 6
)"
    );
}

TEST_CASE("LoopUnrollBasic")
{
    // forward loops
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,2 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 2
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
RETURN R0 1
)"
    );

    // backward loops
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=2,1,-1 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 1
SETTABLEN R1 R0 1
RETURN R0 1
)"
    );

    // loops with step that doesn't divide to-from
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,4,2 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 3
SETTABLEN R1 R0 3
RETURN R0 1
)"
    );

    // empty loops
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=2,1 do
end
)",
                   0,
                   2
               ),
        R"(
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollNegativeZero")
{
    ScopedFastFlag luauCompileLoopUnrollNegativeZero{FFlag::LuauCompileLoopUnrollNegativeZero, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i = -0, 1 do
    consume(i)
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 1 [consume]
LOADK R1 K2 [-0]
CALL R0 1 0
GETIMPORT R0 1 [consume]
LOADN R1 1
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollNested")
{
    // we can unroll nested loops just fine
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=0,1 do
    for j=0,1 do
        t[i*2+(j+1)] = 0
    end
end
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 0
SETTABLEN R1 R0 1
LOADN R1 0
SETTABLEN R1 R0 2
LOADN R1 0
SETTABLEN R1 R0 3
LOADN R1 0
SETTABLEN R1 R0 4
RETURN R0 0
)"
    );

    // if the inner loop is too expensive, we won't unroll the outer loop though, but we'll still unroll the inner loop!
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=0,3 do
    for j=0,3 do
        t[i*4+(j+1)] = 0
    end
end
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R3 0
LOADN R1 3
LOADN R2 1
FORNPREP R1 L1
L0: MULK R5 R3 K1 [4]
ADDK R4 R5 K0 [1]
LOADN R5 0
SETTABLE R5 R0 R4
MULK R5 R3 K1 [4]
ADDK R4 R5 K2 [2]
LOADN R5 0
SETTABLE R5 R0 R4
MULK R5 R3 K1 [4]
ADDK R4 R5 K3 [3]
LOADN R5 0
SETTABLE R5 R0 R4
MULK R5 R3 K1 [4]
ADDK R4 R5 K1 [4]
LOADN R5 0
SETTABLE R5 R0 R4
FORNLOOP R1 L0
L1: RETURN R0 0
)"
    );

    // note, we sometimes can even unroll a loop with varying internal iterations
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=0,1 do
    for j=0,i do
        t[i*2+(j+1)] = 0
    end
end
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 0
SETTABLEN R1 R0 1
LOADN R1 0
SETTABLEN R1 R0 3
LOADN R1 0
SETTABLEN R1 R0 4
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollUnsupported")
{
    // can't unroll loops with non-constant bounds
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=x,y,z do
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R2 1 [x]
GETIMPORT R0 3 [y]
GETIMPORT R1 5 [z]
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );

    // can't unroll loops with bounds where we can't compute trip count
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,1,0 do
end
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
LOADN R0 1
LOADN R1 0
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );

    // can't unroll loops with bounds that might be imprecise (non-integer)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,2,0.1 do
end
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
LOADN R0 2
LOADK R1 K0 [0.10000000000000001]
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );

    // can't unroll loops if the bounds are too large, as it might overflow trip count math
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=4294967295,4294967296 do
end
)",
                   0,
                   2
               ),
        R"(
LOADK R2 K0 [4294967295]
LOADK R0 K1 [4294967296]
LOADN R1 1
FORNPREP R0 L1
L0: FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollControlFlow")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileLoopUnrollThreshold, 50},
        {FInt::LuauCompileLoopUnrollThresholdMaxBoost, 300},
    };

    // break jumps to the end
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,3 do
    if math.random() < 0.5 then
        break
    end
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
L0: RETURN R0 0
)"
    );

    // continue jumps to the next iteration
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,3 do
    if math.random() < 0.5 then
        continue
    end
    print(i)
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L0
GETIMPORT R0 5 [print]
LOADN R1 1
CALL R0 1 0
L0: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L1
GETIMPORT R0 5 [print]
LOADN R1 2
CALL R0 1 0
L1: GETIMPORT R0 2 [math.random]
CALL R0 0 1
LOADK R1 K3 [0.5]
JUMPIFLT R0 R1 L2
GETIMPORT R0 5 [print]
LOADN R1 3
CALL R0 1 0
L2: RETURN R0 0
)"
    );

    // continue needs to properly close upvalues
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,1 do
    local j = global(i)
    print(function() return j end)
    if math.random() < 0.5 then
        continue
    end
    j += 1
end
)",
                   1,
                   2
               ),
        R"(
GETIMPORT R0 1 [global]
LOADN R1 1
CALL R0 1 1
GETIMPORT R1 3 [print]
NEWCLOSURE R2 P0
CAPTURE REF R0
CALL R1 1 0
GETIMPORT R1 6 [math.random]
CALL R1 0 1
LOADK R2 K7 [0.5]
JUMPIFNOTLT R1 R2 L0
CLOSEUPVALS R0
RETURN R0 0
L0: ADDK R0 R0 K8 [1]
CLOSEUPVALS R0
RETURN R0 0
)"
    );

    // this weird contraption just disappears
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,1 do
    for j=1,1 do
        if i == 1 then
            continue
        else
            break
        end
    end
end
)",
                   0,
                   2
               ),
        R"(
RETURN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollNestedClosure")
{
    // if the body has functions that refer to loop variables, we unroll the loop and use MOVE+CAPTURE for upvalues
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,2 do
    local x = function() return i end
end
)",
                   1,
                   2
               ),
        R"(
LOADN R1 1
NEWCLOSURE R0 P0
CAPTURE VAL R1
LOADN R1 2
NEWCLOSURE R0 P0
CAPTURE VAL R1
RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollCost")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileLoopUnrollThreshold, 25},
        {FInt::LuauCompileLoopUnrollThresholdMaxBoost, 300},
    };

    // loops with short body
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,10 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 10
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 2
SETTABLEN R1 R0 2
LOADN R1 3
SETTABLEN R1 R0 3
LOADN R1 4
SETTABLEN R1 R0 4
LOADN R1 5
SETTABLEN R1 R0 5
LOADN R1 6
SETTABLEN R1 R0 6
LOADN R1 7
SETTABLEN R1 R0 7
LOADN R1 8
SETTABLEN R1 R0 8
LOADN R1 9
SETTABLEN R1 R0 9
LOADN R1 10
SETTABLEN R1 R0 10
RETURN R0 1
)"
    );

    // loops with body that's too long
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,100 do
    t[i] = i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R3 1
LOADN R1 100
LOADN R2 1
FORNPREP R1 L1
L0: SETTABLE R3 R0 R3
FORNLOOP R1 L0
L1: RETURN R0 1
)"
    );

    // loops with body that's long but has a high boost factor due to constant folding
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,25 do
    t[i] = i * i * i
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 0
LOADN R1 1
SETTABLEN R1 R0 1
LOADN R1 8
SETTABLEN R1 R0 2
LOADN R1 27
SETTABLEN R1 R0 3
LOADN R1 64
SETTABLEN R1 R0 4
LOADN R1 125
SETTABLEN R1 R0 5
LOADN R1 216
SETTABLEN R1 R0 6
LOADN R1 343
SETTABLEN R1 R0 7
LOADN R1 512
SETTABLEN R1 R0 8
LOADN R1 729
SETTABLEN R1 R0 9
LOADN R1 1000
SETTABLEN R1 R0 10
LOADN R1 1331
SETTABLEN R1 R0 11
LOADN R1 1728
SETTABLEN R1 R0 12
LOADN R1 2197
SETTABLEN R1 R0 13
LOADN R1 2744
SETTABLEN R1 R0 14
LOADN R1 3375
SETTABLEN R1 R0 15
LOADN R1 4096
SETTABLEN R1 R0 16
LOADN R1 4913
SETTABLEN R1 R0 17
LOADN R1 5832
SETTABLEN R1 R0 18
LOADN R1 6859
SETTABLEN R1 R0 19
LOADN R1 8000
SETTABLEN R1 R0 20
LOADN R1 9261
SETTABLEN R1 R0 21
LOADN R1 10648
SETTABLEN R1 R0 22
LOADN R1 12167
SETTABLEN R1 R0 23
LOADN R1 13824
SETTABLEN R1 R0 24
LOADN R1 15625
SETTABLEN R1 R0 25
RETURN R0 1
)"
    );

    // loops with body that's long and doesn't have a high boost factor
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}
for i=1,10 do
    t[i] = math.abs(math.sin(i))
end
return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 10
LOADN R3 1
LOADN R1 10
LOADN R2 1
FORNPREP R1 L3
L0: FASTCALL1 24 R3 L1
MOVE R6 R3
GETIMPORT R5 2 [math.sin]
CALL R5 1 1
L1: FASTCALL1 2 R5 L2
GETIMPORT R4 4 [math.abs]
CALL R4 1 1
L2: SETTABLE R4 R0 R3
FORNLOOP R1 L0
L3: RETURN R0 1
)"
    );
}

TEST_CASE("LoopUnrollMutable")
{
    // can't unroll loops that mutate iteration variable
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i=1,3 do
    i = 3
    print(i) -- should print 3 three times in a row
end
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
LOADN R0 3
LOADN R1 1
FORNPREP R0 L1
L0: MOVE R3 R2
LOADN R3 3
GETIMPORT R4 1 [print]
MOVE R5 R3
CALL R4 1 0
FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollCostBuiltins")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileLoopUnrollThreshold, 25},
        {FInt::LuauCompileLoopUnrollThresholdMaxBoost, 300},
    };

    // this loop uses builtins and is close to the cost budget so it's important that we model builtins as cheaper than regular calls
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function cipher(block, nonce)
    for i = 0,3 do
        block[i + 1] = bit32.band(bit32.rshift(nonce, i * 8), 0xff)
    end
end
)",
                   0,
                   2
               ),
        R"(
FASTCALL2K 39 R1 K0 L0 [0]
MOVE R4 R1
LOADK R5 K0 [0]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L0: FASTCALL2K 29 R3 K4 L1 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L1: SETTABLEN R2 R0 1
FASTCALL2K 39 R1 K7 L2 [8]
MOVE R4 R1
LOADK R5 K7 [8]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L2: FASTCALL2K 29 R3 K4 L3 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L3: SETTABLEN R2 R0 2
FASTCALL2K 39 R1 K8 L4 [16]
MOVE R4 R1
LOADK R5 K8 [16]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L4: FASTCALL2K 29 R3 K4 L5 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L5: SETTABLEN R2 R0 3
FASTCALL2K 39 R1 K9 L6 [24]
MOVE R4 R1
LOADK R5 K9 [24]
GETIMPORT R3 3 [bit32.rshift]
CALL R3 2 1
L6: FASTCALL2K 29 R3 K4 L7 [255]
LOADK R4 K4 [255]
GETIMPORT R2 6 [bit32.band]
CALL R2 2 1
L7: SETTABLEN R2 R0 4
RETURN R0 0
)"
    );

    // note that if we break compiler's ability to reason about bit32 builtin the loop is no longer unrolled as it's too expensive
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
bit32 = {}

function cipher(block, nonce)
    for i = 0,3 do
        block[i + 1] = bit32.band(bit32.rshift(nonce, i * 8), 0xff)
    end
end
)",
                   0,
                   2
               ),
        R"(
LOADN R4 0
LOADN R2 3
LOADN R3 1
FORNPREP R2 L1
L0: ADDK R5 R4 K0 [1]
GETGLOBAL R6 K1 ['bit32']
GETTABLEKS R6 R6 K2 ['band']
GETGLOBAL R7 K1 ['bit32']
GETTABLEKS R7 R7 K3 ['rshift']
MOVE R8 R1
MULK R9 R4 K4 [8]
CALLFB R7 2 1 [0]
LOADN R8 255
CALLFB R6 2 1 [1]
SETTABLE R6 R0 R5
FORNLOOP R2 L0
L1: RETURN R0 0
)"
    );

    // additionally, if we pass too many constants the builtin stops being cheap because of argument setup
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function cipher(block, nonce)
    for i = 0,3 do
        block[i + 1] = bit32.band(bit32.rshift(nonce, i * 8), 0xff, 0xff, 0xff, 0xff, 0xff)
    end
end
)",
                   0,
                   2
               ),
        R"(
LOADN R4 0
LOADN R2 3
LOADN R3 1
FORNPREP R2 L3
L0: ADDK R5 R4 K0 [1]
MULK R9 R4 K1 [8]
FASTCALL2 39 R1 R9 L1
MOVE R8 R1
GETIMPORT R7 4 [bit32.rshift]
CALL R7 2 1
L1: LOADN R8 255
LOADN R9 255
LOADN R10 255
LOADN R11 255
LOADN R12 255
FASTCALL 29 L2
GETIMPORT R6 6 [bit32.band]
CALL R6 6 1
L2: SETTABLE R6 R0 R5
FORNLOOP R2 L0
L3: RETURN R0 0
)"
    );
}

TEST_CASE("LoopUnrollEmpty")
{
    // zero roundtrip loops are counted as zero-cost by the cost model and have to be zero-cost when compiled
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {}

for i=1,24 do
    for j=1,0 do
        j = ...
        for k=1,8 do
            t[k] = i * j * k
        end
    end
end

return t
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R0 0 8
RETURN R0 1
)"
    );
}

TEST_CASE("InlineBasic")
{
    // inline function that returns a constant
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return 42
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // inline function that returns the argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // inline function that returns one of the two arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b, c)
    if a then
        return b
    else
        return c
    end
end

local x = foo(true, math.random(), 5)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETIMPORT R2 3 [math.random]
CALL R2 0 1
MOVE R1 R2
RETURN R1 1
)"
    );

    // inline function that returns one of the two arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b, c)
    if a then
        return b
    else
        return c
    end
end

local x = foo(true, 5, math.random())
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETIMPORT R2 3 [math.random]
CALL R2 0 1
LOADN R1 5
RETURN R1 1
)"
    );
}

TEST_CASE("InlineProhibited")
{
    // we can't inline variadic functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(...)
    return 42
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    // we can't inline any functions in modules with getfenv/setfenv
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return 42
end

local x = foo()
getfenv()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
GETIMPORT R2 2 [getfenv]
CALL R2 0 0
RETURN R1 1
)"
    );
}

TEST_CASE("InlineProhibitedRecursion")
{
    // we can't inline recursive invocations of functions in the functions
    // this is actually profitable in certain cases, but it complicates the compiler as it means a local has multiple registers/values

    // in this example, inlining is blocked because we're compiling fact() and we don't yet have the cost model / profitability data for fact()
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function fact(n)
    return if n <= 1 then 1 else fact(n-1)*n
end

return fact
)",
                   0,
                   2
               ),
        R"(
LOADN R2 1
JUMPIFNOTLE R0 R2 L0
LOADN R1 1
RETURN R1 1
L0: GETUPVAL R2 U0
SUBK R3 R0 K0 [1]
CALLFB R2 1 1 [0]
MUL R1 R2 R0
RETURN R1 1
)"
    );

    // in this example, inlining of fact() succeeds, but the nested call to fact() fails since fact is already on the inline stack
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function fact(n)
    return if n <= 1 then 1 else fact(n-1)*n
end

local function factsafe(n)
    assert(n >= 1)
    return fact(n)
end

return factsafe
)",
                   1,
                   2
               ),
        R"(
LOADN R3 1
JUMPIFLE R3 R0 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: FASTCALL1 1 R2 L2
GETIMPORT R1 1 [assert]
CALL R1 1 0
L2: LOADN R2 1
JUMPIFNOTLE R0 R2 L3
LOADN R1 1
RETURN R1 1
L3: GETUPVAL R2 U0
SUBK R3 R0 K2 [1]
CALLFB R2 1 1 [0]
MUL R1 R2 R0
RETURN R1 1
)"
    );
}

TEST_CASE("InlineNestedLoops")
{
    // functions with basic loops get inlined
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(t)
    for i=1,3 do
        t[i] = i
    end
    return t
end

local x = foo({})
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
NEWTABLE R1 0 0
LOADN R2 1
SETTABLEN R2 R1 1
LOADN R2 2
SETTABLEN R2 R1 2
LOADN R2 3
SETTABLEN R2 R1 3
RETURN R1 1
)"
    );

    // we can even unroll the loops based on inline argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(t, n)
    for i=1, n do
        t[i] = i
    end
    return t
end

local x = foo({}, 3)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
NEWTABLE R1 0 0
LOADN R2 1
SETTABLEN R2 R1 1
LOADN R2 2
SETTABLEN R2 R1 2
LOADN R2 3
SETTABLEN R2 R1 3
RETURN R1 1
)"
    );
}

TEST_CASE("InlineNestedClosures")
{
    // we can inline functions that contain/return functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(x)
    return function(y) return x + y end
end

local x = foo(1)(2)
return x
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R2 1
NEWCLOSURE R1 P1
CAPTURE VAL R2
LOADN R2 2
CALL R1 1 1
RETURN R1 1
)"
    );
}

TEST_CASE("InlineMutate")
{
    // if the argument is mutated, it gets a register even if the value is constant
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = a or 5
    return a
end

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
ORK R1 R1 K1 [5]
RETURN R1 1
)"
    );

    // if the argument is a local, it can be used directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = ...
local y = foo(x)
return y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
MOVE R2 R1
RETURN R2 1
)"
    );

    // ... but if it's mutated, we move it in case it is mutated through a capture during the inlined function
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = ...
x = nil
local y = foo(x)
return y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
LOADNIL R1
MOVE R2 R1
RETURN R2 1
)"
    );

    // we also don't inline functions if they have been assigned to
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

foo = foo

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 1
RETURN R1 1
)"
    );
}

TEST_CASE("InlineUpval")
{
    // if the argument is an upvalue, we naturally need to copy it to a local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local b = ...

function bar()
    local x = foo(b)
    return x
end
)",
                   1,
                   2
               ),
        R"(
GETUPVAL R0 U0
RETURN R0 1
)"
    );

    // if the function uses an upvalue it's more complicated, because the lexical upvalue may become a local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local b = ...

local function foo(a)
    return a + b
end

local x = foo(42)
return x
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['foo']
CAPTURE VAL R0
LOADN R3 42
ADD R2 R3 R0
RETURN R2 1
)"
    );

    // sometimes the lexical upvalue is deep enough that it's still an upvalue though
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local b = ...

function bar()
    local function foo(a)
        return a + b
    end

    local x = foo(42)
    return x
end
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE UPVAL U0
LOADN R2 42
GETUPVAL R3 U0
ADD R1 R2 R3
RETURN R1 1
)"
    );
}

TEST_CASE("InlineCapture")
{
    // if the argument is captured by a nested closure, normally we can rely on capture by value
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return function() return a end
end

local x = ...
local y = foo(x)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
NEWCLOSURE R2 P1
CAPTURE VAL R1
RETURN R2 1
)"
    );

    // if the argument is a constant, we move it to a register so that capture by value can happen
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return function() return a end
end

local y = foo(42)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R2 42
NEWCLOSURE R1 P1
CAPTURE VAL R2
RETURN R1 1
)"
    );

    // if the argument is an externally mutated variable, no copy is needed if it is captured by value
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return function() return a end
end

local x x = 42
local y = foo(x)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADN R1 42
NEWCLOSURE R2 P1
CAPTURE VAL R1
RETURN R2 1
)"
    );

    // finally, if the argument is mutated internally, we must capture it by reference and close the upvalue
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = a or 42
    return function() return a end
end

local y = foo()
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R2
ORK R2 R2 K1 [42]
NEWCLOSURE R1 P1
CAPTURE REF R2
CLOSEUPVALS R2
RETURN R1 1
)"
    );

    // note that capture might need to be performed during the fallthrough block
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = a or 42
    print(function() return a end)
end

local x = ...
local y = foo(x)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
MOVE R3 R1
ORK R3 R3 K1 [42]
GETIMPORT R4 3 [print]
NEWCLOSURE R5 P1
CAPTURE REF R3
CALL R4 1 0
LOADNIL R2
CLOSEUPVALS R3
RETURN R2 1
)"
    );

    // note that mutation and capture might be inside internal control flow
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    if not a then
        local b b = 42
        return function() return b end
    end
end

local x = ...
local y = foo(x)
return y, x
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
JUMPIF R1 L0
LOADNIL R3
LOADN R3 42
NEWCLOSURE R2 P1
CAPTURE REF R3
CLOSEUPVALS R3
JUMP L1
L0: LOADNIL R2
L1: MOVE R3 R1
RETURN R2 2
)"
    );
}

TEST_CASE("InlineFallthrough")
{
    // if the function doesn't return, we still fill the results with nil
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
end

local a, b = foo()
return a, b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADNIL R2
RETURN R1 2
)"
    );

    // this happens even if the function returns conditionally
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    if a then return 42 end
end

local a, b = foo(false)
return a, b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADNIL R2
RETURN R1 2
)"
    );

    // note though that we can't inline a function like this in multret context
    // this is because we don't have a SETTOP instruction
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
end

return foo()
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 -1
RETURN R1 -1
)"
    );
}

TEST_CASE("InlineArgMismatch")
{
    // when inlining a function, we must respect all the usual rules

    // caller might not have enough arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
RETURN R1 1
)"
    );

    // caller might be using multret for arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x = foo(math.modf(1.5))
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADK R3 K1 [1.5]
FASTCALL1 20 R3 L0
GETIMPORT R2 4 [math.modf]
CALL R2 1 2
L0: ADD R1 R2 R3
RETURN R1 1
)"
    );

    // caller might be using varargs for arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x = foo(...)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R2 2
ADD R1 R2 R3
RETURN R1 1
)"
    );

    // caller might have too many arguments, but we still need to compute them for side effects
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local x = foo(42, print())
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETIMPORT R2 2 [print]
CALL R2 0 1
LOADN R1 42
RETURN R1 1
)"
    );

    // caller might not have enough arguments, and the arg might be mutated so it needs a register
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = 42
    return a
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R1
LOADN R1 42
RETURN R1 1
)"
    );
}

TEST_CASE("InlineMultiple")
{
    // we call this with a different set of variable/constant args
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x, y = ...
local a = foo(x, 1)
local b = foo(1, x)
local c = foo(1, 2)
local d = foo(x, y)
return a, b, c, d
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 2
ADDK R3 R1 K1 [1]
LOADN R5 1
ADD R4 R5 R1
LOADN R5 3
ADD R6 R1 R2
RETURN R3 4
)"
    );
}

TEST_CASE("InlineChain")
{
    // inline a chain of functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local function bar(x)
    return foo(x, 1) * foo(x, -1)
end

local function baz()
    return (bar(42))
end

return (baz())
)",
                   3,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
DUPCLOSURE R1 K1 ['bar']
DUPCLOSURE R2 K2 ['baz']
LOADN R4 43
LOADN R5 41
MUL R3 R4 R5
RETURN R3 1
)"
    );
}

TEST_CASE("InlineThresholds")
{
    ScopedFastInt sfis[] = {
        {FInt::LuauCompileInlineThreshold, 25},
        {FInt::LuauCompileInlineThresholdMaxBoost, 300},
        {FInt::LuauCompileInlineDepth, 2},
    };

    // this function has enormous register pressure (50 regs) so we choose not to inline it
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return {{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{{}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}
end

return (foo())
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    // this function has less register pressure but a large cost
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo()
    return {},{},{},{},{}
end

return (foo())
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    // this chain of function is of length 3 but our limit in this test is 2, so we call foo twice
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local function bar(x)
    return foo(x, 1) * foo(x, -1)
end

local function baz()
    return (bar(42))
end

return (baz())
)",
                   3,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
DUPCLOSURE R1 K1 ['bar']
DUPCLOSURE R2 K2 ['baz']
MOVE R4 R0
LOADN R5 42
LOADN R6 1
CALL R4 2 1
MOVE R5 R0
LOADN R6 42
LOADN R7 -1
CALL R5 2 1
MUL R3 R4 R5
RETURN R3 1
)"
    );
}

TEST_CASE("InlineIIFE")
{
    // IIFE with arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function choose(a, b, c)
    return ((function(a, b, c) if a then return b else return c end end)(a, b, c))
end
)",
                   1,
                   2
               ),
        R"(
JUMPIFNOT R0 L0
MOVE R3 R1
RETURN R3 1
L0: MOVE R3 R2
RETURN R3 1
)"
    );

    // IIFE with upvalues
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function choose(a, b, c)
    return ((function() if a then return b else return c end end)())
end
)",
                   1,
                   2
               ),
        R"(
JUMPIFNOT R0 L0
MOVE R3 R1
RETURN R3 1
L0: MOVE R3 R2
RETURN R3 1
)"
    );

    // IIFE with a function exceeding regular inline complexity
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
function test(x)
    local a, b, c = x + 1, x + 2, x + 3
    local r = (function()
        for i in 0, a do
            for j in 0, b do
                if i + j >= c then return 42 end
            end
        end
        return 67
    end)()
    return r + 5
end
)",
                   1,
                   2
               ),
        R"(
ADDK R1 R0 K0 [1]
ADDK R2 R0 K1 [2]
ADDK R3 R0 K2 [3]
LOADN R5 0
MOVE R6 R1
LOADNIL R7
FORGPREP R5 L3
L0: LOADN R10 0
MOVE R11 R2
LOADNIL R12
FORGPREP R10 L2
L1: ADD R15 R8 R13
JUMPIFNOTLE R3 R15 L2
LOADN R4 42
JUMP L4
L2: FORGLOOP R10 L1 1
L3: FORGLOOP R5 L0 1
LOADN R4 67
L4: ADDK R5 R4 K3 [5]
RETURN R5 1
)"
    );

    ScopedFastFlag luauCompileConstantModelIife{FFlag::LuauCompileConstantModelIife, true};

    // IIFE inline cost should be included in the model of the caller
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(x)
    return (function(x)
        return math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
               math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
               math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
               math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
               math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
               math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
               math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x)
    end)(x)
end

local a = f(x) + 5
return a
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['f']
MOVE R2 R0
GETIMPORT R3 3 [x]
CALL R2 1 1
ADDK R1 R2 K1 [5]
RETURN R1 1
)"
    );
}

TEST_CASE("InlineCapturedCallTarget")
{
    ScopedFastFlag luauCompileCapturedCallTarget{FFlag::LuauCompileCapturedCallTarget, true};

    // Inlining cannot store result into the target register if it is captured and might be used to compute the return value

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test()
    local f
    f = function() f = nil end
    f = (function() return f() end)()
    return f
end
)",
                   2,
                   2
               ),
        R"(
LOADNIL R0
NEWCLOSURE R0 P0
CAPTURE REF R0
MOVE R1 R0
CALLFB R1 0 1 [0]
MOVE R0 R1
CLOSEUPVALS R0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local callee
local function invoke()
    return callee()
end

local function test()
    local f
    callee = function() f = nil end
    f = invoke()
    return f
end
)",
                   2,
                   2
               ),
        R"(
LOADNIL R0
NEWCLOSURE R1 P0
CAPTURE REF R0
SETUPVAL R1 U0
GETUPVAL R1 U0
CALLFB R1 0 1 [0]
MOVE R0 R1
CLOSEUPVALS R0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(g, f)
    holder = function() return f end
    f = (function() return g(f) end)()
    return f
end
)",
                   2,
                   2
               ),
        R"(
NEWCLOSURE R2 P0
CAPTURE REF R1
SETGLOBAL R2 K0 ['holder']
MOVE R2 R0
MOVE R3 R1
CALLFB R2 1 1 [0]
MOVE R1 R2
CLOSEUPVALS R1
RETURN R1 1
)"
    );
}

TEST_CASE("InlineRecurseArguments")
{
    // the example looks silly but we preserve it verbatim as it was found by fuzzer for a previous version of the compiler
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
end
foo(foo(foo,foo(foo,foo))[foo])
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADNIL R3
LOADNIL R2
GETTABLE R1 R2 R0
RETURN R0 0
)"
    );

    // verify that invocations of the inlined function in any position for computing the arguments to itself compile
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x, y, z = ...

return foo(foo(x, y), foo(z, 1))
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 3
ADD R5 R1 R2
ADDK R6 R3 K1 [1]
ADD R4 R5 R6
RETURN R4 1
)"
    );

    // verify that invocations of the inlined function in any position for computing the arguments to itself compile, including constants and locals
    // note that foo(k1, k2) doesn't get constant folded, so there's still actual math emitted for some of the calls below
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b)
    return a + b
end

local x, y, z = ...

return
    foo(foo(1, 2), 3),
    foo(1, foo(2, 3)),
    foo(x, foo(2, 3)),
    foo(x, foo(y, 3)),
    foo(x, foo(y, z)),
    foo(x+0, foo(y, z)),
    foo(x+0, foo(y+0, z)),
    foo(x+0, foo(y, z+0)),
    foo(1, foo(x, y))
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 3
LOADN R5 3
ADDK R4 R5 K1 [3]
LOADN R6 5
LOADN R7 1
ADD R5 R7 R6
LOADN R7 5
ADD R6 R1 R7
ADDK R8 R2 K1 [3]
ADD R7 R1 R8
ADD R9 R2 R3
ADD R8 R1 R9
ADDK R10 R1 K2 [0]
ADD R11 R2 R3
ADD R9 R10 R11
ADDK R11 R1 K2 [0]
ADDK R13 R2 K2 [0]
ADD R12 R13 R3
ADD R10 R11 R12
ADDK R12 R1 K2 [0]
ADDK R14 R3 K2 [0]
ADD R13 R2 R14
ADD R11 R12 R13
ADD R13 R1 R2
LOADN R14 1
ADD R12 R14 R13
RETURN R4 9
)"
    );
}

TEST_CASE("InlineFastCallK")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function set(l0)
    rawset({}, l0)
end

set(false)
set({})
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['set']
NEWTABLE R2 0 0
FASTCALL2K 49 R2 K1 L0 [false]
LOADK R3 K1 [false]
GETIMPORT R1 3 [rawset]
CALL R1 2 0
L0: NEWTABLE R1 0 0
NEWTABLE R3 0 0
FASTCALL2 49 R3 R1 L1
MOVE R4 R1
GETIMPORT R2 3 [rawset]
CALL R2 2 0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("InlineExprIndexK")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local _ = function(l0)
local _ = nil
while _(_)[_] do
end
end
local _ = _(0)[""]
if _ then
do
for l0=0,8 do
end
end
elseif _ then
_ = nil
do
for l0=0,8 do
return true
end
end
end
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 []
L0: LOADNIL R4
LOADNIL R5
CALL R4 1 1
LOADNIL R5
GETTABLE R3 R4 R5
JUMPIFNOT R3 L1
JUMPBACK L0
L1: LOADNIL R2
GETTABLEKS R1 R2 K1 ['']
JUMPIFNOT R1 L2
RETURN R0 0
L2: JUMPIFNOT R1 L3
LOADNIL R1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
LOADB R2 1
RETURN R2 1
L3: RETURN R0 0
)"
    );
}

TEST_CASE("InlineHiddenMutation")
{
    // when the argument is assigned inside the function, we can't reuse the local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    a = 42
    return a
end

local x = ...
local y = foo(x :: number)
return y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
MOVE R2 R1
LOADN R2 42
RETURN R2 1
)"
    );

    // and neither can we do that when it's assigned outside the function
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    mutator()
    return a
end

local x = ...
mutator = function() x = 42 end

local y = foo(x :: number)
return y
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
GETVARARGS R1 1
NEWCLOSURE R2 P1
CAPTURE REF R1
SETGLOBAL R2 K1 ['mutator']
MOVE R2 R1
GETGLOBAL R3 K1 ['mutator']
CALL R3 0 0
CLOSEUPVALS R1
RETURN R2 1
)"
    );
}

TEST_CASE("InlineMultret")
{
    // inlining a function in multret context is prohibited since we can't adjust L->top outside of CALL/GETVARARGS
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a()
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // however, if we can deduce statically that a function always returns a single value, the inlining will work
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // this analysis will also propagate through other functions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

local function bar(a)
    return foo(a)
end

return bar(42)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
DUPCLOSURE R1 K1 ['bar']
LOADN R2 42
RETURN R2 1
)"
    );

    // we currently don't do this analysis fully for recursive functions since they can't be inlined anyway
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return foo(a)
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
CAPTURE VAL R0
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // we do this for builtins though as we assume getfenv is not used or is not changing arity
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return math.abs(a)
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );
}

TEST_CASE("InlineNonConstInitializers")
{

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function caller(f)
    f(1)
end

local function callback(n)
    print(n + 5)
end

caller(callback)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['caller']
DUPCLOSURE R1 K1 ['callback']
GETIMPORT R2 3 [print]
LOADN R3 6
CALL R2 1 0
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

local function greater(a, b)
    return a > b
end

test(x, y, z, greater)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R3 K0 ['test']
DUPCLOSURE R4 K1 ['greater']
JUMPIFLT R1 R0 L0
LOADB R5 0 +1
L0: LOADB R5 1
L1: JUMPIFNOT R5 L3
JUMPIFLT R2 R1 L2
LOADB R5 0 +1
L2: LOADB R5 1
L3: RETURN R0 0
)"
    );

    // inlined when passed as a temporary
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

test(x, y, z, function(a, b) return a > b end)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R3 K0 ['test']
DUPCLOSURE R4 K1 []
JUMPIFLT R1 R0 L0
LOADB R5 0 +1
L0: LOADB R5 1
L1: JUMPIFNOT R5 L3
JUMPIFLT R2 R1 L2
LOADB R5 0 +1
L2: LOADB R5 1
L3: RETURN R0 0
)"
    );

    // inlined passed as an upvalue
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

local function greater(a, b)
    return a > b
end

local function bar(x, y, z)
    return test(x, y, z, greater)
end
)",
                   2,
                   2
               ),
        R"(
GETUPVAL R4 U0
JUMPIFLT R1 R0 L0
LOADB R3 0 +1
L0: LOADB R3 1
L1: JUMPIFNOT R3 L3
JUMPIFLT R2 R1 L2
LOADB R3 0 +1
L2: LOADB R3 1
L3: RETURN R3 1
)"
    );

    // not inlined when the upvalue is mutable
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(a, b, c, comp)
    return comp(a, b) and comp(b, c)
end

local function greater(a, b)
    return a > b
end

local function bar(x, y, z)
    return test(x, y, z, greater)
end

greater = function(a, b) return a < b end
)",
                   2,
                   2
               ),
        R"(
GETUPVAL R4 U0
MOVE R5 R4
MOVE R6 R0
MOVE R7 R1
CALLFB R5 2 1 [0]
MOVE R3 R5
JUMPIFNOT R3 L0
MOVE R5 R4
MOVE R6 R1
MOVE R7 R2
CALLFB R5 2 1 [1]
MOVE R3 R5
L0: RETURN R3 1
)"
    );

    // not inlined when argument itself is mutable
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z, debug = ...
local function test(a, b, c, comp)
    if debug then comp = function(a, b) return a >= b end end

    return comp(a, b) and comp(b, c)
end

test(x, y, z, function(a, b) return a > b end)
)",
                   3,
                   2
               ),
        R"(
GETVARARGS R0 4
DUPCLOSURE R4 K0 ['test']
CAPTURE VAL R3
DUPCLOSURE R5 K1 []
JUMPIFNOT R3 L0
DUPCLOSURE R5 K2 []
L0: MOVE R6 R5
MOVE R7 R0
MOVE R8 R1
CALL R6 2 1
JUMPIFNOT R6 L1
MOVE R6 R5
MOVE R7 R1
MOVE R8 R2
CALL R6 2 1
L1: RETURN R0 0
)"
    );

    // inline builtins
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function test(a, b, c, d, op)
    return op(a, b) * op(c, d)
end

local min = math.min

local r1 = test(x, y, 2, 4, math.max)
local r2 = test(x, y, 2, 4, min)
local r3 = test(x, y, 2, 4, z)

return r1, r2, r3
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R3 K0 ['test']
GETIMPORT R4 3 [math.min]
GETIMPORT R6 5 [math.max]
FASTCALL2 18 R0 R1 L0
MOVE R8 R0
MOVE R9 R1
MOVE R7 R6
CALL R7 2 1
L0: MULK R5 R7 K6 [4]
FASTCALL2 19 R0 R1 L1
MOVE R8 R0
MOVE R9 R1
MOVE R7 R4
CALL R7 2 1
L1: MULK R6 R7 K7 [2]
MOVE R7 R2
MOVE R8 R0
MOVE R9 R1
CALL R7 2 1
MOVE R8 R2
LOADN R9 2
LOADN R10 4
CALL R8 2 1
MUL R4 R7 R8
MOVE R7 R4
RETURN R5 3
)"
    );
}

TEST_CASE("InlineNonArgumentConstConditionals")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local test = false

local function foo(a)
    if test then
        for i = 1,10 do
            print(table.unpack(table.create(100, i)))
        end
    end
    return a + 42
end

local x = foo(1)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 43
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local test = true

local function foo(a)
    if not test then
        for i = 1,10 do
            print(table.unpack(table.create(100, i)))
        end
    end
    return a + 42
end

local x = foo(1)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 43
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local test = false

local function foo(a)
    if not test then
        return a + 42
    end

    for i = 1,10 do
        print(table.unpack(table.create(100, i)))
    end
end

local x = foo(1)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 43
RETURN R1 1
)"
    );
}

TEST_CASE("InlineConstConditionals")
{
    // the most expensive part does not participate in cost model if branches are const
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    if a == 1 then
        return 42
    elseif a == 2 then
        return -1
    else
        for i = 1,10 do
            print(table.unpack(table.create(100, i)))
        end
    end
end

local x = foo(1)
local y = foo(2)
return x, y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
LOADN R2 -1
RETURN R1 2
)"
    );

    // constant conditions can be deeply nested
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    local s = 0
    for i = 1,5 do
        if a == 1 then
            s += i
        elseif a == 2 then
            s -= i
        else
            print(table.unpack(table.create(100, i)))
        end
    end
    return s
end

local x = foo(1)
local y = foo(2)
return x, y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 0
ADDK R1 R1 K1 [1]
ADDK R1 R1 K2 [2]
ADDK R1 R1 K3 [3]
ADDK R1 R1 K4 [4]
ADDK R1 R1 K5 [5]
LOADN R2 0
SUBK R2 R2 K1 [1]
SUBK R2 R2 K2 [2]
SUBK R2 R2 K3 [3]
SUBK R2 R2 K4 [4]
SUBK R2 R2 K5 [5]
RETURN R1 2
)"
    );

    // works in if-else expressions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a, b, c, d)
    return if a > 10 then a + b else magic({a, b, c}, {d})
end

local x = foo(20, 1, 2, 3, 4, 5)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 21
RETURN R1 1
)"
    );

    // collapsing long if chains
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function funnyhex(a)
    local z = string.byte('0')
    local set = "0123456789abcdef"
    if a < 10 then return string.sub(set, a+1, a+1)
    elseif a < 100 then return `{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    elseif a < 1000 then return `{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    elseif a < 10000 then return `{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    elseif a < 100000 then return `{string.sub(set, (a/10000)%10+1, (a/10000)%10+1)}{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}`
    else return tostring(a) end
end

local a = funnyhex(1)
local b = funnyhex(24)
local c = funnyhex(560)
local d = funnyhex(8943)
local e = funnyhex(46825)
return a, b, c, d, e
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['funnyhex']
LOADK R1 K1 ['1']
LOADK R2 K2 ['24']
LOADK R3 K3 ['560']
LOADK R4 K4 ['8943']
LOADK R5 K5 ['46825']
RETURN R1 5
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function funnyhex(a)
    local z = string.byte('0')
    local set = "0123456789abcdef"
    if a < 10 then return string.sub(set, a+1, a+1) end
    if a < 100 then return `{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    if a < 1000 then return `{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    if a < 10000 then return `{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    if a < 100000 then return `{string.sub(set, (a/10000)%10+1, (a/10000)%10+1)}{string.sub(set, (a/1000)%10+1, (a/1000)%10+1)}{string.sub(set, (a/100)%10+1, (a/100)%10+1)}{string.sub(set, (a/10)%10+1, (a/10)%10+1)}{string.sub(set, a%10+1, a%10+1)}` end
    return tostring(a)
end

local a = funnyhex(1)
local b = funnyhex(24)
local c = funnyhex(560)
local d = funnyhex(8943)
local e = funnyhex(46825)
return a, b, c, d, e
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['funnyhex']
LOADK R1 K1 ['1']
LOADK R2 K2 ['24']
LOADK R3 K3 ['560']
LOADK R4 K4 ['8943']
LOADK R5 K5 ['46825']
RETURN R1 5
)"
    );
}

TEST_CASE("InlineLoopIteration")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    local s = 0
    for i = 1,a do
        s += i
    end
    return s
end

local x = foo(3)
local y = foo(100)
return x, y
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 0
ADDK R1 R1 K1 [1]
ADDK R1 R1 K2 [2]
ADDK R1 R1 K3 [3]
MOVE R2 R0
LOADN R3 100
CALL R2 1 1
RETURN R1 2
)"
    );
}

TEST_CASE("InlineOnlyRemoveTerminatingJump")
{

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local props = {}
local changes = {}

local function perform(name, valueType, updateFunction)
    local valueObj = script:FindFirstChild(name)

    if valueObj then
        props[name] = valueObj.Value
    else
        return
    end

    if updateFunction then
        changes[name] = valueObj.Changed:Connect(function(newValue)
            props[name] = newValue
            updateFunction()
        end)
    end
end

local function performAll()
    perform("InitialElevation", "NumberValue", nil)
    perform("InitialDistance", "NumberValue", nil)

    print("done");
end
)",
                   2,
                   2
               ),
        R"(
GETIMPORT R0 1 [script]
LOADK R2 K2 ['InitialElevation']
NAMECALL R0 R0 K3 ['FindFirstChild']
CALLFB R0 2 1 [0]
JUMPIFNOT R0 L0
GETUPVAL R1 U0
GETTABLEKS R2 R0 K4 ['Value']
SETTABLEKS R2 R1 K2 ['InitialElevation']
JUMP L0
JUMP L0
L0: GETIMPORT R0 1 [script]
LOADK R2 K5 ['InitialDistance']
NAMECALL R0 R0 K3 ['FindFirstChild']
CALLFB R0 2 1 [1]
JUMPIFNOT R0 L1
GETUPVAL R1 U0
GETTABLEKS R2 R0 K4 ['Value']
SETTABLEKS R2 R1 K5 ['InitialDistance']
JUMP L1
JUMP L1
L1: GETIMPORT R0 7 [print]
LOADK R1 K8 ['done']
CALLFB R0 1 0 [2]
RETURN R0 0
)"
    );
}

TEST_CASE("InlineTableFunction")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
return t.f(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
} :: any
return t.f(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
local g = t.f
return g(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
GETTABLEKS R1 R0 K0 ['f']
LOADN R2 101
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
return (t).f(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end
}
return t.f<<number>>(100)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    // cannot inline if the table escapes
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = {
    f = function(x) return x + 1 end
}
id(t)
return t.f(1)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 2
DUPCLOSURE R2 K3 ['f']
SETTABLEKS R2 R1 K1 ['f']
GETTABLEKS R2 R1 K1 ['f']
LOADN R3 1
CALL R2 1 -1
RETURN R2 -1
)"
    );

    // cannot inline if the table is mutated (individual key mutability is not tracked)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { f = function(x) return x + 1 end }
t.g = print
return t.f(1)
)",
                   1,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
GETIMPORT R1 4 [print]
SETTABLEKS R1 R0 K5 ['g']
GETTABLEKS R1 R0 K0 ['f']
LOADN R2 1
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // empty key handling
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    [""] = "anything",
    f = function(x) return x + 1 end
}
return t.f(100)
)",
                   1,
                   2
               ),
        R"(
NEWTABLE R0 2 0
LOADK R1 K0 ['anything']
SETTABLEKS R1 R0 K1 ['']
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K3 ['f']
LOADN R1 101
RETURN R1 1
)"
    );

    // duplicate key handling
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end,
    ["f"] = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
NEWTABLE R0 2 0
DUPCLOSURE R1 K0 ['f']
SETTABLEKS R1 R0 K1 ['f']
DUPCLOSURE R1 K2 []
SETTABLEKS R1 R0 K1 ['f']
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = {
    f = function(x) return x + 1 end,
    f = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
DUPTABLE R0 1
DUPCLOSURE R1 K2 ['f']
SETTABLEKS R1 R0 K0 ['f']
DUPCLOSURE R1 K3 ['f']
SETTABLEKS R1 R0 K0 ['f']
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local k = "f"
local t = {
    f = function(x) return x + 1 end,
    [k] = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
NEWTABLE R0 2 0
DUPCLOSURE R1 K0 ['f']
SETTABLEKS R1 R0 K1 ['f']
DUPCLOSURE R1 K2 []
SETTABLEKS R1 R0 K1 ['f']
LOADN R1 2
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local k = ...
local t = {
    f = function(x) return x + 1 end,
    [k] = function() return 2 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
NEWTABLE R1 2 0
DUPCLOSURE R2 K0 ['f']
SETTABLEKS R2 R1 K1 ['f']
DUPCLOSURE R2 K2 []
SETTABLE R2 R1 R0
GETTABLEKS R2 R1 K1 ['f']
LOADN R3 100
CALL R2 1 -1
RETURN R2 -1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local k = ...
local t = {
    [k] = function() return 2 end,
    f = function(x) return x + 1 end
}
return t.f(100)
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
NEWTABLE R1 2 0
DUPCLOSURE R2 K0 []
SETTABLE R2 R1 R0
DUPCLOSURE R2 K1 ['f']
SETTABLEKS R2 R1 K2 ['f']
LOADN R2 101
RETURN R2 1
)"
    );
}

TEST_CASE("InlineElideTemporaries")
{
    // 'id' elides the move by pointing the argument at the target and 'accum' elides the move by pointing the local 's' to the target
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end

local function accum(n: number)
  local s = 0
  for i = 1,n do s += i end
  return s
end

local b = id(accum(4))
return b
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPCLOSURE R1 K1 ['accum']
LOADN R2 0
ADDK R2 R2 K2 [1]
ADDK R2 R2 K3 [2]
ADDK R2 R2 K4 [3]
ADDK R2 R2 K5 [4]
RETURN R2 1
)"
    );

    // Elide moves to ADD temporaries by pointing the local 's' to the target
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function accum(n: number)
local s = 0
for i = 1,n do s += i end
return s
end

local b = accum(3) + accum(5)
return b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['accum']
LOADN R2 0
ADDK R2 R2 K1 [1]
ADDK R2 R2 K2 [2]
ADDK R2 R2 K3 [3]
LOADN R3 0
ADDK R3 R3 K1 [1]
ADDK R3 R3 K2 [2]
ADDK R3 R3 K3 [3]
ADDK R3 R3 K4 [4]
ADDK R3 R3 K5 [5]
ADD R1 R2 R3
RETURN R1 1
)"
    );

    // 'id' elides the move by pointing the argument at the target local
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = ...
local function id(x) return x end

local b = id(a)
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
MOVE R2 R0
RETURN R2 1
)"
    );

    // 'id' elides the move by pointing the argument at the return temporary
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = ...
local function id(x) return x end
return id(a)
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
RETURN R0 1
)"
    );

    // Moves are elided even in deep chains of identity functions (identity functions are useful for type inference helper functions)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = ...

local function id(x) return x end

local b = id(id(id(id(a))))
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
MOVE R2 R0
RETURN R2 1
)"
    );

    // Non-captured local move arrives at the ADDK arguments directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = ...

local function id(x) return x end

local b = id(a) + 2
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
ADDK R2 R0 K1 [2]
RETURN R2 1
)"
    );

    // Non-captured local moves arrive at the ADD arguments directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(x) return x end

local b = id(x) + id(y)
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
ADD R3 R0 R1
RETURN R3 1
)"
    );

    // Computed argument flows directly into the target register
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(x) return x end

local b = id(x + 1)
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
ADDK R1 R0 K1 [1]
RETURN R1 1
)"
    );

    // Check that there are no issues with varargs
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end

local b = id(...)
return b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
GETVARARGS R1 1
RETURN R1 1
)"
    );

    // Result is assigned to a target mutable local directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(x) return x end
y = id(x)
return y
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
MOVE R1 R0
RETURN R1 1
)"
    );

    // SETLIST protocol requires copies
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(x) return x end
local t = {id(x), id(y)}
return t
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
NEWTABLE R3 0 2
MOVE R4 R0
MOVE R5 R1
SETLIST R3 R4 2 [1]
RETURN R3 1
)"
    );

    // Locals flow to fixed fastcall arguments directly (slow path performs the copies)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(x) return x end
local b = math.max(id(x), id(y))
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
FASTCALL2 18 R0 R1 L0
MOVE R4 R0
MOVE R5 R1
GETIMPORT R3 3 [math.max]
CALL R3 2 1
L0: RETURN R3 1
)"
    );

    // Mutable argument can use the target non-captured local directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function inc(n)
    n += 1
    return n
end
local b = inc(x)
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['inc']
MOVE R1 R0
ADDK R1 R1 K1 [1]
RETURN R1 1
)"
    );

    // Mutable local can use the target non-captured local directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function choose(cond)
    local r = 0
    if cond then r = 1; return r end
    r = 2; return r
end
local b = choose(x)
return b
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['choose']
LOADN R1 0
JUMPIFNOT R0 L0
LOADN R1 1
RETURN R1 1
L0: LOADN R1 2
RETURN R1 1
)"
    );

    // Separate case to cover table access instructions
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(v) return v end
return id(x).name
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
GETTABLEKS R3 R0 K1 ['name']
RETURN R3 1
)"
    );

    // During inlining of an outer call, inner arguments can also be redirected to target argument registers
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x, y, z = ...
local function id(v) return v end
local function pick(a, b) return a + b end
local r = pick(id(x), id(y))
return r
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 3
DUPCLOSURE R2 K0 ['id']
DUPCLOSURE R3 K1 ['pick']
ADD R4 R0 R1
RETURN R4 1
)"
    );
}

TEST_CASE("InlineElideCaptured")
{
    // Locals captured by reference cannot elide the move
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = ...

local function inc(x)
    local capx = function() return x end
    x = x + 1
    return x
end

a = inc(a)
return a
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['inc']
MOVE R2 R0
NEWCLOSURE R3 P1
CAPTURE REF R2
ADDK R2 R2 K1 [1]
MOVE R0 R2
CLOSEUPVALS R2
RETURN R0 1
)"
    );

    // When captured by value, we can skip the move and use the target register directly
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = ...

local function id(x)
    local snap = function() return x end
    return x
end

a = id(a)
return a
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
NEWCLOSURE R2 P1
CAPTURE VAL R0
RETURN R0 1
)"
    );

    // Target local might also be captured
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a = 5
local m = function() a = 42 end

local function id(x)
    m()
    return x
end

a = id(a)
return a
)",
                   2,
                   2
               ),
        R"(
LOADN R0 5
NEWCLOSURE R1 P0
CAPTURE REF R0
NEWCLOSURE R2 P1
CAPTURE REF R0
MOVE R3 R0
LOADN R0 42
MOVE R0 R3
CLOSEUPVALS R0
RETURN R0 1
)"
    );

    // Do not elide final result move when source register is captured (in expressions)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x = ...
function evil() x = 42; return -100 end
local function id(v) return v end
return id(x) + evil()
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
NEWCLOSURE R1 P0
CAPTURE REF R0
SETGLOBAL R1 K0 ['evil']
DUPCLOSURE R1 K1 ['id']
MOVE R3 R0
GETGLOBAL R4 K0 ['evil']
CALL R4 0 1
ADD R2 R3 R4
CLOSEUPVALS R0
RETURN R2 1
)"
    );

    // Do not elide final result move when source register is captured (in fastcalls)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x = ...
function evil() x = 42; return -100 end
local function id(v) return v end
return math.max(id(x), (evil()))
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
NEWCLOSURE R1 P0
CAPTURE REF R0
SETGLOBAL R1 K0 ['evil']
DUPCLOSURE R1 K1 ['id']
MOVE R3 R0
GETGLOBAL R4 K0 ['evil']
CALL R4 0 1
FASTCALL2 18 R3 R4 L0
GETIMPORT R2 4 [math.max]
CALL R2 2 1
L0: CLOSEUPVALS R0
RETURN R2 1
)"
    );

    // Can elide final result move when source register is not captured (in expressions)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x = ...
local function id(v) return v end
function ext() return -100 end
return id(x) + ext()
)",
                   2,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
DUPCLOSURE R2 K1 ['ext']
SETGLOBAL R2 K2 ['ext']
GETGLOBAL R4 K2 ['ext']
CALL R4 0 1
ADD R2 R0 R4
RETURN R2 1
)"
    );

    // Redirecting an inlined argument must preserve the copy when a later argument mutates its captured source
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function outer(x)
    local function evil()
        x = 42
        return -100
    end

    local function id(v) return v end
    local function add(a, b) return a + b end

    return add(id(x), evil())
end
)",
                   3,
                   2
               ),
        R"(
NEWCLOSURE R1 P0
CAPTURE REF R0
DUPCLOSURE R2 K0 ['id']
DUPCLOSURE R3 K1 ['add']
MOVE R5 R0
LOADN R0 42
LOADN R6 -100
ADD R4 R5 R6
CLOSEUPVALS R0
RETURN R4 1
)"
    );
}

TEST_CASE("InlineElideAliased")
{
    // Argument storage cannot alias the result target when result construction may overwrite it before the argument is read
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function copy(v)
    return {v[1]}
end

local x = {42}
x = copy(x)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['copy']
NEWTABLE R1 0 1
LOADN R2 42
SETLIST R1 R2 1 [1]
MOVE R2 R1
NEWTABLE R1 0 1
GETTABLEN R3 R2 1
SETLIST R1 R3 1 [1]
RETURN R1 1
)"
    );

    // Same issue can happen with a local copy (since non-mutable copies just assign target local storage to the source)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function copy(v)
    local alias = v
    return {alias[1]}
end

local x = {42}
x = copy(x)
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['copy']
NEWTABLE R1 0 1
LOADN R2 42
SETLIST R1 R2 1 [1]
MOVE R2 R1
NEWTABLE R1 0 1
GETTABLEN R3 R2 1
SETLIST R1 R3 1 [1]
RETURN R1 1
)"
    );

    // Argument and return target storage can be aliased only when no other access can observe the aliasing
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function outer(a)
    local seen = 0

    local function first(x, y)
        seen = y
        return x
    end

    a = first(a + 1, a)
    return a, seen
end
)",
                   1,
                   2
               ),
        R"(
LOADN R1 0
NEWCLOSURE R2 P0
CAPTURE REF R1
ADDK R3 R0 K0 [1]
MOVE R4 R0
MOVE R1 R4
MOVE R0 R3
CLOSEUPVALS R1
RETURN R0 2
)"
    );

    // Target register cannot be used if it's still needed to evaluate the argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local f = ...
local function id(v) return v end

local x = {42}
x = id(f(x))
return x
)",
                   1,
                   2
               ),
        R"(
GETVARARGS R0 1
DUPCLOSURE R1 K0 ['id']
NEWTABLE R2 0 1
LOADN R3 42
SETLIST R2 R3 1 [1]
MOVE R3 R0
MOVE R4 R2
CALL R3 1 1
MOVE R2 R3
RETURN R2 1
)"
    );
}

TEST_CASE("InlineNoElideWhenNoTarget")
{
    // there is no target register when return values are not used, so no move elision is needed
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function make()
    local result = {}
    result.V = {1, 2, 3}
    return result
end

make()
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['make']
NEWTABLE R1 1 0
NEWTABLE R2 0 3
LOADN R3 1
LOADN R4 2
LOADN R5 3
SETLIST R2 R3 3 [1]
SETTABLEKS R2 R1 K1 ['V']
RETURN R0 0
)"
    );
}

TEST_CASE("ReturnConsecutive")
{
    // we can return a single local directly
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return x
)"),
        R"(
GETVARARGS R0 1
RETURN R0 1
)"
    );

    // or multiple, when they are allocated in consecutive registers
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return x, y
)"),
        R"(
GETVARARGS R0 2
RETURN R0 2
)"
    );

    // but not if it's an expression
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return x, y + 1
)"),
        R"(
GETVARARGS R0 2
MOVE R2 R0
ADDK R3 R1 K0 [1]
RETURN R2 2
)"
    );

    // or a local with wrong register number (but we can reduce the size of the moved tail)
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return y, x
)"),
        R"(
GETVARARGS R0 2
MOVE R2 R0
RETURN R1 2
)"
    );

    // also double check the optimization doesn't trip on no-argument return (these are rare)
    CHECK_EQ(
        "\n" + compileFunction0(R"(
return
)"),
        R"(
RETURN R0 0
)"
    );

    // this optimization also works in presence of group / type casts
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return (x), y :: number
)"),
        R"(
GETVARARGS R0 2
RETURN R0 2
)"
    );
}

TEST_CASE("OptimizationLevel")
{
    // at optimization level 1, no inlining is performed
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );

    // you can override the level from 1 to 2 to force it
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
--!optimize 2
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // you can also override it externally
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
LOADN R1 42
RETURN R1 1
)"
    );

    // ... after which you can downgrade it back via hot comment
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
--!optimize 1
local function foo(a)
    return a
end

return foo(42)
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADN R2 42
CALL R1 1 -1
RETURN R1 -1
)"
    );
}

TEST_CASE("BuiltinFolding")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return
    math.abs(-42),
    math.acos(1),
    math.asin(0),
    math.atan2(0, 1),
    math.atan(0),
    math.ceil(1.5),
    math.cosh(0),
    math.cos(0),
    math.deg(3.14159265358979323846),
    math.exp(0),
    math.floor(-1.5),
    math.fmod(7, 3),
    math.ldexp(0.5, 3),
    math.log10(100),
    math.log(1),
    math.log(4, 2),
    math.log(64, 4),
    math.max(1, 2, 3),
    math.min(1, 2, 3),
    math.pow(3, 3),
    math.floor(math.rad(180)),
    math.sinh(0),
    math.sin(0),
    math.sqrt(9),
    math.tanh(0),
    math.tan(0),
    bit32.arshift(-10, 1),
    bit32.arshift(10, 1),
    bit32.band(1, 3),
    bit32.bnot(-2),
    bit32.bor(1, 2),
    bit32.bxor(3, 7),
    bit32.btest(1, 3),
    bit32.extract(100, 1, 3),
    bit32.lrotate(100, -1),
    bit32.lshift(100, 1),
    bit32.replace(100, 5, 1, 3),
    bit32.rrotate(100, -1),
    bit32.rshift(100, 1),
    type(100),
    string.byte("a"),
    string.byte("abc", 2),
    string.len("abc"),
    typeof(true),
    math.clamp(-1, 0, 1),
    math.sign(77),
    math.round(7.6),
    bit32.extract(-1, 31),
    bit32.replace(100, 1, 0),
    math.log(100, 10),
    typeof(nil),
    type(vector.create(1, 0, 0)),
    (type("fin")),
    math.isnan(0/0),
    math.isnan(0),
    math.isinf(math.huge),
    math.isinf(-4),
    math.isfinite(42),
    math.isfinite(-math.huge)
)",
                   0,
                   2
               ),
        R"(
LOADN R0 42
LOADN R1 0
LOADN R2 0
LOADN R3 0
LOADN R4 0
LOADN R5 2
LOADN R6 1
LOADN R7 1
LOADN R8 180
LOADN R9 1
LOADN R10 -2
LOADN R11 1
LOADN R12 4
LOADN R13 2
LOADN R14 0
LOADN R15 2
LOADN R16 3
LOADN R17 3
LOADN R18 1
LOADN R19 27
LOADN R20 3
LOADN R21 0
LOADN R22 0
LOADN R23 3
LOADN R24 0
LOADN R25 0
LOADK R26 K0 [4294967291]
LOADN R27 5
LOADN R28 1
LOADN R29 1
LOADN R30 3
LOADN R31 4
LOADB R32 1
LOADN R33 2
LOADN R34 50
LOADN R35 200
LOADN R36 106
LOADN R37 200
LOADN R38 50
LOADK R39 K1 ['number']
LOADN R40 97
LOADN R41 98
LOADN R42 3
LOADK R43 K2 ['boolean']
LOADN R44 0
LOADN R45 1
LOADN R46 8
LOADN R47 1
LOADN R48 101
LOADN R49 2
LOADK R50 K3 ['nil']
LOADK R51 K4 ['vector']
LOADK R52 K5 ['string']
LOADB R53 1
LOADB R54 0
LOADB R55 1
LOADB R56 0
LOADB R57 1
LOADB R58 0
RETURN R0 59
)"
    );
}

TEST_CASE("BuiltinFoldingProhibited")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return
    math.abs(),
    math.max(1, true),
    string.byte("abc", 42),
    bit32.rshift(10, 42),
    bit32.extract(1, 2, "3"),
    bit32.bor(1, true),
    bit32.band(1, true),
    bit32.bxor(1, true),
    bit32.btest(1, true),
    math.min(1, true),
    typeof(vector.create(1, 0, 0))
)",
                   0,
                   2
               ),
        R"(
FASTCALL 2 L0
GETIMPORT R0 2 [math.abs]
CALL R0 0 1
L0: LOADN R2 1
FASTCALL2K 18 R2 K3 L1 [true]
LOADK R3 K3 [true]
GETIMPORT R1 5 [math.max]
CALL R1 2 1
L1: LOADK R3 K6 ['abc']
FASTCALL2K 41 R3 K7 L2 [42]
LOADK R4 K7 [42]
GETIMPORT R2 10 [string.byte]
CALL R2 2 1
L2: LOADN R4 10
FASTCALL2K 39 R4 K7 L3 [42]
LOADK R5 K7 [42]
GETIMPORT R3 13 [bit32.rshift]
CALL R3 2 1
L3: LOADN R5 1
LOADN R6 2
LOADK R7 K14 ['3']
FASTCALL 34 L4
GETIMPORT R4 16 [bit32.extract]
CALL R4 3 1
L4: LOADN R6 1
FASTCALL2K 31 R6 K3 L5 [true]
LOADK R7 K3 [true]
GETIMPORT R5 18 [bit32.bor]
CALL R5 2 1
L5: LOADN R7 1
FASTCALL2K 29 R7 K3 L6 [true]
LOADK R8 K3 [true]
GETIMPORT R6 20 [bit32.band]
CALL R6 2 1
L6: LOADN R8 1
FASTCALL2K 32 R8 K3 L7 [true]
LOADK R9 K3 [true]
GETIMPORT R7 22 [bit32.bxor]
CALL R7 2 1
L7: LOADN R9 1
FASTCALL2K 33 R9 K3 L8 [true]
LOADK R10 K3 [true]
GETIMPORT R8 24 [bit32.btest]
CALL R8 2 1
L8: LOADN R10 1
FASTCALL2K 19 R10 K3 L9 [true]
LOADK R11 K3 [true]
GETIMPORT R9 26 [math.min]
CALL R9 2 1
L9: LOADK R11 K27 [1, 0, 0]
FASTCALL1 44 R11 L10
GETIMPORT R10 29 [typeof]
CALL R10 1 1
L10: RETURN R0 11
)"
    );
}

TEST_CASE("BuiltinFoldingProhibitedCoverage")
{
    const char* builtins[] = {
        "math.abs",  "math.acos",   "math.asin",   "math.atan2",    "math.atan",     "math.ceil",    "math.cosh",     "math.cos",      "math.deg",
        "math.exp",  "math.floor",  "math.fmod",   "math.ldexp",    "math.log10",    "math.log",     "math.max",      "math.min",      "math.pow",
        "math.rad",  "math.sinh",   "math.sin",    "math.sqrt",     "math.tanh",     "math.tan",     "bit32.arshift", "bit32.band",    "bit32.bnot",
        "bit32.bor", "bit32.bxor",  "bit32.btest", "bit32.extract", "bit32.lrotate", "bit32.lshift", "bit32.replace", "bit32.rrotate", "bit32.rshift",
        "type",      "string.byte", "string.len",  "typeof",        "math.clamp",    "math.sign",    "math.round",
    };

    for (const char* func : builtins)
    {
        std::string source = "return ";
        source += func;
        source += "()";

        std::string bc = compileFunction(source.c_str(), 0, 2);

        CHECK(bc.find("FASTCALL") != std::string::npos);
    }
}

TEST_CASE("BuiltinFoldingMultret")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local NoLanes: Lanes = --[[                             ]] 0b0000000000000000000000000000000
local OffscreenLane: Lane = --[[                        ]] 0b1000000000000000000000000000000

local function getLanesToRetrySynchronouslyOnError(root: FiberRoot): Lanes
    local everythingButOffscreen = bit32.band(root.pendingLanes, bit32.bnot(OffscreenLane))
    if everythingButOffscreen ~= NoLanes then
        return everythingButOffscreen
    end
    if bit32.band(everythingButOffscreen, OffscreenLane) ~= 0 then
        return OffscreenLane
    end
    return NoLanes
end
)",
                   0,
                   2
               ),
        R"(
GETTABLEKS R2 R0 K0 ['pendingLanes']
FASTCALL2K 29 R2 K1 L0 [3221225471]
LOADK R3 K1 [3221225471]
GETIMPORT R1 4 [bit32.band]
CALL R1 2 1
L0: JUMPXEQKN R1 K5 L1 [0]
RETURN R1 1
L1: FASTCALL2K 29 R1 K6 L2 [1073741824]
MOVE R3 R1
LOADK R4 K6 [1073741824]
GETIMPORT R2 4 [bit32.band]
CALL R2 2 1
L2: JUMPXEQKN R2 K5 L3 [0]
LOADK R2 K6 [1073741824]
RETURN R2 1
L3: LOADN R2 0
RETURN R2 1
)"
    );

    // Note: similarly, here we should have folded the return value but haven't because it's the last call in the sequence
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.abs(-42)
)",
                   0,
                   2
               ),
        R"(
LOADN R0 42
RETURN R0 1
)"
    );
}

TEST_CASE("BuiltinFoldingProhibitedInOptions")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::CompileOptions options;
    options.optimizationLevel = 2;

    // math.floor from the test is excluded in this list on purpose
    static const char* kDisabledBuiltins[] = {"tostring", "math.abs", "math.sqrt", nullptr};
    options.disabledBuiltins = kDisabledBuiltins;

    Luau::compileOrThrow(bcb, "return math.abs(-42), math.floor(-1.5), math.sqrt(9), (tostring(2))", options);

    std::string result = bcb.dumpFunction(0);

    CHECK_EQ(
        "\n" + result,
        R"(
GETIMPORT R0 2 [math.abs]
LOADN R1 -42
CALL R0 1 1
LOADN R1 -2
GETIMPORT R2 4 [math.sqrt]
LOADN R3 9
CALL R2 1 1
GETIMPORT R3 6 [tostring]
LOADN R4 2
CALL R3 1 1
RETURN R0 4
)"
    );
}

TEST_CASE("LocalReassign")
{
    // locals can be re-assigned and the register gets reused
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = a
    return c + b
end
)"),
        R"(
ADD R2 R0 R1
RETURN R2 1
)"
    );

    // this works if the expression is using type casts or grouping
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = (a :: number)
    return c + b
end
)"),
        R"(
ADD R2 R0 R1
RETURN R2 1
)"
    );

    // the optimization requires that neither local is mutated
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = a
    c += 0
    local d = b
    b += 0
    return c + d
end
)"),
        R"(
MOVE R2 R0
ADDK R2 R2 K0 [0]
MOVE R3 R1
ADDK R1 R1 K0 [0]
ADD R4 R2 R3
RETURN R4 1
)"
    );

    // sanity check for two values
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c = a
    local d = b
    return c + d
end
)"),
        R"(
ADD R2 R0 R1
RETURN R2 1
)"
    );

    // note: we currently only support this for single assignments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function test(a, b)
    local c, d = a, b
    return c + d
end
)"),
        R"(
MOVE R2 R0
MOVE R3 R1
ADD R4 R2 R3
RETURN R4 1
)"
    );

    // of course, captures capture the original register as well (by value since it's immutable)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test(a, b)
    local c = a
    local d = b
    return function() return c + d end
end
)",
                   1
               ),
        R"(
NEWCLOSURE R2 P0
CAPTURE VAL R0
CAPTURE VAL R1
RETURN R2 1
)"
    );
}

TEST_CASE("MultipleAssignments")
{
    // order of assignments is left to right
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b
        a, b = f(1), f(2)
    )"),
        R"(
LOADNIL R0
LOADNIL R1
GETIMPORT R2 1 [f]
LOADN R3 1
CALL R2 1 1
MOVE R0 R2
GETIMPORT R2 1 [f]
LOADN R3 2
CALL R2 1 1
MOVE R1 R2
RETURN R0 0
)"
    );

    // this includes table assignments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local t
        t[1], t[2] = 3, 4
    )"),
        R"(
LOADNIL R0
LOADNIL R1
LOADN R2 3
LOADN R3 4
SETTABLEN R2 R0 1
SETTABLEN R3 R1 2
RETURN R0 0
)"
    );

    // semantically, we evaluate the right hand side first; this allows us to e.g swap elements in a table easily
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local t = ...
        t[1], t[2] = t[2], t[1]
    )"),
        R"(
GETVARARGS R0 1
GETTABLEN R1 R0 2
GETTABLEN R2 R0 1
SETTABLEN R1 R0 1
SETTABLEN R2 R0 2
RETURN R0 0
)"
    );

    // however, we need to optimize local assignments; to do this well, we need to handle assignment conflicts
    // let's first go through a few cases where there are no conflicts:

    // when multiple assignments have no conflicts (all local vars are read after being assigned), codegen is the same as a series of single
    // assignments
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local xm1, x, xp1, xi = ...

        xm1,x,xp1,xi = x,xp1,xp1+1,xi-1
    )"),
        R"(
GETVARARGS R0 4
MOVE R0 R1
MOVE R1 R2
ADDK R2 R2 K0 [1]
SUBK R3 R3 K0 [1]
RETURN R0 0
)"
    );

    // similar example to above from a more complex case
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d, e, f, g, h, t1, t2 = ...

        h, g, f, e, d, c, b, a = g, f, e, d + t1, c, b, a, t1 + t2
    )"),
        R"(
GETVARARGS R0 10
MOVE R7 R6
MOVE R6 R5
MOVE R5 R4
ADD R4 R3 R8
MOVE R3 R2
MOVE R2 R1
MOVE R1 R0
ADD R0 R8 R9
RETURN R0 0
)"
    );

    // when locals have a conflict, we assign temporaries instead of locals, and at the end copy the values back
    // the basic example of this is a swap/rotate
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a, b = b, a
    )"),
        R"(
GETVARARGS R0 2
MOVE R2 R1
MOVE R1 R0
MOVE R0 R2
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c = ...
        a, b, c = c, a, b
    )"),
        R"(
GETVARARGS R0 3
MOVE R3 R2
MOVE R4 R0
MOVE R2 R1
MOVE R0 R3
MOVE R1 R4
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c = ...
        a, b, c = b, c, a
    )"),
        R"(
GETVARARGS R0 3
MOVE R3 R1
MOVE R1 R2
MOVE R2 R0
MOVE R0 R3
RETURN R0 0
)"
    );

    // multiple assignments with multcall handling - foo() evaluates to temporary registers and they are copied out to target
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d = ...
        a, b, c, d = 1, foo()
    )"),
        R"(
GETVARARGS R0 4
LOADN R0 1
GETIMPORT R4 1 [foo]
CALL R4 0 3
MOVE R1 R4
MOVE R2 R5
MOVE R3 R6
RETURN R0 0
)"
    );

    // note that during this we still need to handle local reassignment, eg when table assignments are performed
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d = ...
        a, b[a], c[d], d = 1, foo()
    )"),
        R"(
GETVARARGS R0 4
LOADN R4 1
GETIMPORT R6 1 [foo]
CALL R6 0 3
SETTABLE R6 R1 R0
SETTABLE R7 R2 R3
MOVE R0 R4
MOVE R3 R8
RETURN R0 0
)"
    );

    // multiple assignments with multcall handling - foo evaluates to a single argument so all remaining locals are assigned to nil
    // note that here we don't assign the locals directly, as this case is very rare so we use the similar code path as above
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b, c, d = ...
        a, b, c, d = 1, foo
    )"),
        R"(
GETVARARGS R0 4
LOADN R0 1
GETIMPORT R4 1 [foo]
LOADNIL R5
LOADNIL R6
MOVE R1 R4
MOVE R2 R5
MOVE R3 R6
RETURN R0 0
)"
    );

    // note that we also try to use locals as a source of assignment directly when assigning fields; this works using old local value when possible
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a[1], a[2] = b, b + 1
    )"),
        R"(
GETVARARGS R0 2
ADDK R2 R1 K0 [1]
SETTABLEN R1 R0 1
SETTABLEN R2 R0 2
RETURN R0 0
)"
    );

    // ... of course if the local is reassigned, we defer the assignment until later
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        b, a[1] = 42, b
    )"),
        R"(
GETVARARGS R0 2
LOADN R2 42
SETTABLEN R1 R0 1
MOVE R1 R2
RETURN R0 0
)"
    );

    // when there are more expressions when values, we evaluate them for side effects, but they also participate in conflict handling
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a, b = 1, 2, a + b
    )"),
        R"(
GETVARARGS R0 2
LOADN R2 1
LOADN R3 2
ADD R4 R0 R1
MOVE R0 R2
MOVE R1 R3
RETURN R0 0
)"
    );

    // because we perform assignments to complex l-values after assignments to locals, we make sure register conflicts are tracked accordingly
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        local a, b = ...
        a[1], b = b, b + 1
    )"),
        R"(
GETVARARGS R0 2
ADDK R2 R1 K0 [1]
SETTABLEN R1 R0 1
MOVE R1 R2
RETURN R0 0
)"
    );
}

TEST_CASE("BuiltinExtractK")
{
    // below, K0 refers to a packed f+w constant for bit32.extractk builtin
    // K1 and K2 refer to 1 and 3 and are only used during fallback path
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local v = ...

return bit32.extract(v, 1, 3)
)"),
        R"(
GETVARARGS R0 1
FASTCALL2K 59 R0 K0 L0 [65]
MOVE R2 R0
LOADK R3 K1 [1]
LOADK R4 K2 [3]
GETIMPORT R1 5 [bit32.extract]
CALL R1 3 -1
L0: RETURN R1 -1
)"
    );
}

TEST_CASE("SkipSelfAssignment")
{
    CHECK_EQ("\n" + compileFunction0("local a a = a"), R"(
LOADNIL R0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a a = a :: number"), R"(
LOADNIL R0
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a a = (((a)))"), R"(
LOADNIL R0
RETURN R0 0
)");

    // Keep it on optimization level 0
    CHECK_EQ("\n" + compileFunction("local a a = a", 0, 0), R"(
LOADNIL R0
MOVE R0 R0
RETURN R0 0
)");
}

TEST_CASE("ElideJumpAfterIf")
{
    // break refers to outer loop => we can elide unconditional branches
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local foo, bar = ...
repeat
    if foo then break
    elseif bar then break
    end
    print(1234)
until foo == bar
)"),
        R"(
GETVARARGS R0 2
L0: JUMPIFNOT R0 L1
RETURN R0 0
L1: JUMPIF R1 L2
GETIMPORT R2 1 [print]
LOADN R3 1234
CALL R2 1 0
JUMPIFEQ R0 R1 L2
JUMPBACK L0
L2: RETURN R0 0
)"
    );

    // break refers to inner loop => branches remain
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local foo, bar = ...
repeat
    if foo then while true do break end
    elseif bar then while true do break end
    end
    print(1234)
until foo == bar
)"),
        R"(
GETVARARGS R0 2
L0: JUMPIFNOT R0 L1
JUMP L2
JUMPBACK L2
JUMP L2
L1: JUMPIFNOT R1 L2
JUMP L2
JUMPBACK L2
L2: GETIMPORT R2 1 [print]
LOADN R3 1234
CALL R2 1 0
JUMPIFEQ R0 R1 L3
JUMPBACK L0
L3: RETURN R0 0
)"
    );
}

TEST_CASE("BuiltinArity")
{
    // by default we can't assume that we know parameter/result count for builtins as they can be overridden at runtime
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.abs(unknown())
)",
                   0,
                   1
               ),
        R"(
GETIMPORT R1 1 [unknown]
CALL R1 0 -1
FASTCALL 2 L0
GETIMPORT R0 4 [math.abs]
CALL R0 -1 -1
L0: RETURN R0 -1
)"
    );

    // however, when using optimization level 2, we assume compile time knowledge about builtin behavior even if we can't deoptimize that with fenv
    // in the test case below, this allows us to synthesize a more efficient FASTCALL1 (and use a fixed-return call to unknown)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.abs(unknown())
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R1 1 [unknown]
CALL R1 0 1
FASTCALL1 2 R1 L0
GETIMPORT R0 4 [math.abs]
CALL R0 1 1
L0: RETURN R0 1
)"
    );

    // some builtins are variadic, and as such they can't use fixed-length fastcall variants
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return math.max(0, unknown())
)",
                   0,
                   2
               ),
        R"(
LOADN R1 0
GETIMPORT R2 1 [unknown]
CALL R2 0 -1
FASTCALL 18 L0
GETIMPORT R0 4 [math.max]
CALL R0 -1 1
L0: RETURN R0 1
)"
    );

    // some builtins are not variadic but don't have a fixed number of arguments; we currently don't optimize this although we might start to in the
    // future
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return bit32.extract(0, 1, unknown())
)",
                   0,
                   2
               ),
        R"(
LOADN R1 0
LOADN R2 1
GETIMPORT R3 1 [unknown]
CALL R3 0 -1
FASTCALL 34 L0
GETIMPORT R0 4 [bit32.extract]
CALL R0 -1 1
L0: RETURN R0 1
)"
    );

    // some builtins are not variadic and have a fixed number of arguments but are not none-safe, meaning that we can't replace calls that may
    // return none with calls that will return nil
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
return type(unknown())
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R1 1 [unknown]
CALL R1 0 -1
FASTCALL 40 L0
GETIMPORT R0 3 [type]
CALL R0 -1 1
L0: RETURN R0 1
)"
    );

    // importantly, this optimization also helps us get around the multret inlining restriction for builtin wrappers
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function new()
    return setmetatable({}, MT)
end

return new()
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['new']
NEWTABLE R2 0 0
GETIMPORT R3 2 [MT]
FASTCALL2 61 R2 R3 L0
GETIMPORT R1 4 [setmetatable]
CALL R1 2 1
L0: RETURN R1 1
)"
    );

    // note that the results of this optimization are benign in fixed-arg contexts which dampens the effect of fenv substitutions on correctness in
    // practice
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x = ...
local y, z = type(x)
return type(y, z)
)",
                   0,
                   2
               ),
        R"(
GETVARARGS R0 1
FASTCALL1 40 R0 L0
MOVE R2 R0
GETIMPORT R1 1 [type]
CALL R1 1 2
L0: FASTCALL2 40 R1 R2 L1
MOVE R4 R1
MOVE R5 R2
GETIMPORT R3 1 [type]
CALL R3 2 1
L1: RETURN R3 1
)"
    );
}

TEST_CASE("EncodedTypeTable")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: string, num: number)
    print(test)
end

function myfunc2(test: number?)
end

function myfunc3(test: string, n: number)
end

function myfunc4(test: string | number, n: number)
end

-- Promoted to function(any, any) since general unions are not supported.
-- Functions with all `any` parameters will have omitted type info.
function myfunc5(test: string | number, n: number | boolean)
end

function myfunc6(test: (number) -> string)
end

function myfunc7(test: true)
end

function myfunc8(test: "str")
end

myfunc('test')
)"),
        R"(
0: function(string, number)
1: function(number?)
2: function(string, number)
3: function(any, number)
5: function(function)
6: function(boolean)
7: function(string)
)"
    );

    CHECK_EQ(
        "\n" + compileTypeTable(R"(
local Str = {
    a = 1
}

-- Implicit `self` parameter is automatically assumed to be table type.
function Str:test(n: number)
    print(self.a, n)
end

Str:test(234)
)"),
        R"(
0: function(table, number)
)"
    );
}

TEST_CASE("HostTypesAreUserdata")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: string, num: number)
    print(test)
end

function myfunc2(test: Instance, num: number)
end

type Foo = string

function myfunc3(test: string, n: Foo)
end

function myfunc4<Bar>(test: Bar, n: Part)
end
)"),
        R"(
0: function(string, number)
1: function(userdata, number)
2: function(string, string)
3: function(any, userdata)
)"
    );
}

TEST_CASE("HostTypesVector")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: Instance, pos: Vector3)
end

function myfunc2<Vector3>(test: Instance, pos: Vector3)
end

do
    type Vector3 = number

    function myfunc3(test: Instance, pos: Vector3)
    end
end
)"),
        R"(
0: function(userdata, vector)
1: function(userdata, any)
2: function(userdata, number)
)"
    );
}

TEST_CASE("BuiltinTypeVector")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: Instance, pos: vector)
end
)"),
        R"(
0: function(userdata, vector)
)"
    );
}

TEST_CASE("TypeAliasScoping")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
do
    type Part = number
end

function myfunc1(test: Part, num: number)
end

do
    type Part = number

    function myfunc2(test: Part, num: number)
    end
end

repeat
    type Part = number
until (function(test: Part, num: number) end)()

function myfunc4(test: Instance, num: number)
end

type Instance = string
)"),
        R"(
0: function(userdata, number)
1: function(number, number)
2: function(number, number)
3: function(string, number)
)"
    );
}

TEST_CASE("TypeAliasResolve")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
type Foo1 = number
type Foo2 = { number }
type Foo3 = Part
type Foo4 = Foo1
type Foo5<X> = X

function myfunc(f1: Foo1, f2: Foo2, f3: Foo3, f4: Foo4, f5: Foo5<number>)
end

function myfuncerr(f1: Foo1<string>, f2: Foo5)
end

)"),
        R"(
0: function(number, table, userdata, number, any)
1: function(number, any)
)"
    );

    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function foo(l0: t0, l1: number)
end
export type t0 = (t0) | (t0)
)"),
        R"(
0: function(any, number)
)"
    );
}

TEST_CASE("TypeUnionIntersection")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: string | nil, foo: nil)
end

function myfunc2(test: string & nil, foo: nil)
end

function myfunc3(test: string | number, foo: nil)
end

function myfunc4(test: string & number, foo: nil)
end
)"),
        R"(
0: function(string?, nil)
1: function(any, nil)
2: function(any, nil)
3: function(any, nil)
)"
    );
}

TEST_CASE("TypeGroup")
{
    CHECK_EQ(
        "\n" + compileTypeTable(R"(
function myfunc(test: (string), foo: nil)
end

function myfunc2(test: (string | nil), foo: nil)
end
)"),
        R"(
0: function(string, nil)
1: function(string?, nil)
)"
    );
}

TEST_CASE("BuiltinFoldMathK")
{
    // Each value is doubled since the test source code multiplies by 2.
    std::vector<std::pair<std::string, std::string>> testCases = {
        {"pi", "6.2831853071795862"},
        {"e", "5.4365636569180902"},
        {"phi", "3.2360679774997898"},
        {"sqrt2", "2.8284271247461903"},
        {"tau", "12.566370614359172"},
    };

    auto replaceAtSymbolWithText = [](const std::string& source, const std::string& text) -> std::string
    {
        std::string result;
        for (char c : source)
        {
            if (c == '@')
                result += text;
            else
                result += c;
        }
        return result;
    };

    for (const auto& [constant, folded] : testCases)
    {
        // we can fold math constants at optimization level 2
        std::string sourceCode = replaceAtSymbolWithText(
            R"(
            function test()
                return @ * 2
            end
        )",
            "math." + constant
        );
        std::string expectedBytecodeO2 = replaceAtSymbolWithText(
            "LOADK R0 K0 [@]\n"
            "RETURN R0 1\n",
            folded
        );
        CHECK_EQ(compileFunction(sourceCode.c_str(), 0, 2), expectedBytecodeO2);

        // we don't do this at optimization level 1 because it may interfere with environment substitution
        std::string expectedBytecodeO1 = replaceAtSymbolWithText(
            "GETIMPORT R1 3 [math.@]\n"
            "MULK R0 R1 K0 [2]\n"
            "RETURN R0 1\n",
            constant
        );
        CHECK_EQ(compileFunction(sourceCode.c_str(), 0, 1), expectedBytecodeO1);

        // we also don't do it if math global is assigned to
        std::string sourceCodeWithAssignment = replaceAtSymbolWithText(
            R"(
            function test()
                return @ * 2
            end

            math = { pi = 4 }
        )",
            "math." + constant
        );
        std::string expectedBytecodeWithAssignment = replaceAtSymbolWithText(
            "GETGLOBAL R1 K1 ['math']\n"
            "GETTABLEKS R1 R1 K2 ['@']\n"
            "MULK R0 R1 K0 [2]\n"
            "RETURN R0 1\n",
            constant
        );

        CHECK_EQ(compileFunction(sourceCodeWithAssignment.c_str(), 0, 2), expectedBytecodeWithAssignment);
    }
}

TEST_CASE("NoBuiltinFoldFenv")
{
    // builtin folding is disabled when getfenv/setfenv is used in the module
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
getfenv()

function test()
    return math.pi, math.sin(0)
end
)",
                   0,
                   2
               ),
        R"(
GETIMPORT R0 2 [math.pi]
LOADN R2 0
FASTCALL1 24 R2 L0
GETIMPORT R1 4 [math.sin]
CALL R1 1 1
L0: RETURN R0 2
)"
    );
}

TEST_CASE("IfThenElseAndOr")
{
    // if v then v else k can be optimized to ORK
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return if x then x else 0
)"),
        R"(
GETVARARGS R0 1
ORK R1 R0 K0 [0]
RETURN R1 1
)"
    );

    // if v then v else l can be optimized to OR
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then x else y
)"),
        R"(
GETVARARGS R0 2
OR R2 R0 R1
RETURN R2 1
)"
    );

    // this also works in presence of type casts
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then x :: number else 0
)"),
        R"(
GETVARARGS R0 2
ORK R2 R0 K0 [0]
RETURN R2 1
)"
    );

    // if v then k else v can be optimized to ANDK
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return if x then 0 else x
)"),
        R"(
GETVARARGS R0 1
ANDK R1 R0 K0 [0]
RETURN R1 1
)"
    );

    // if v then l else v can be optimized to AND
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then y else x
)"),
        R"(
GETVARARGS R0 2
AND R2 R0 R1
RETURN R2 1
)"
    );

    // this also works in presence of type casts
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
return if x then y else x :: number
)"),
        R"(
GETVARARGS R0 2
AND R2 R0 R1
RETURN R2 1
)"
    );

    // all of the above work when the target is a temporary register, which is safe because the value is only mutated once
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x, y = ...
x = if x then x else y
x = if x then y else x
)"),
        R"(
GETVARARGS R0 2
OR R0 R0 R1
AND R0 R0 R1
RETURN R0 0
)"
    );

    // note that we can't do this transformation if the expression has possible side effects
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = ...
return if x.data then x.data else 0
)"),
        R"(
GETVARARGS R0 1
GETTABLEKS R2 R0 K0 ['data']
JUMPIFNOT R2 L0
GETTABLEKS R1 R0 K0 ['data']
RETURN R1 1
L0: LOADN R1 0
RETURN R1 1
)"
    );
}

TEST_CASE("SideEffects")
{
    // we do not evaluate expressions in some cases when we know they can't carry side effects
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x = 5, print
local y = 5, 42
local z = 5, table.find -- considered side effecting because of metamethods
)"),
        R"(
LOADN R0 5
LOADN R1 5
LOADN R2 5
GETIMPORT R3 2 [table.find]
RETURN R0 0
)"
    );

    // this also applies to returns in cases where a function gets inlined
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function test1()
    return 42
end

local function test2()
    return print
end

local function test3()
    return function() print(test3) end
end

local function test4()
    return table.find -- considered side effecting because of metamethods
end

test1()
test2()
test3()
test4()
)",
                   5,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['test1']
DUPCLOSURE R1 K1 ['test2']
DUPCLOSURE R2 K2 ['test3']
CAPTURE VAL R2
DUPCLOSURE R3 K3 ['test4']
GETIMPORT R4 6 [table.find]
RETURN R0 0
)"
    );
}

TEST_CASE("IfElimination")
{
    // if the left hand side of a condition is constant, it constant folds and we don't emit the branch
    CHECK_EQ("\n" + compileFunction0("local a = false if a and b then b() end"), R"(
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = true if a or b then b() end"), R"(
GETIMPORT R0 1 [b]
CALL R0 0 0
RETURN R0 0
)");

    // of course this keeps the other branch if present
    CHECK_EQ("\n" + compileFunction0("local a = false if a and b then b() else return 42 end"), R"(
LOADN R0 42
RETURN R0 1
)");

    CHECK_EQ("\n" + compileFunction0("local a = true if a or b then b() else return 42 end"), R"(
GETIMPORT R0 1 [b]
CALL R0 0 0
RETURN R0 0
)");

    // if the right hand side is constant, the condition doesn't constant fold but we still could eliminate one of the branches for 'a and K'
    CHECK_EQ("\n" + compileFunction0("local a = false if b and a then return 1 end"), R"(
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = false if b and a then return 1 else return 2 end"), R"(
LOADN R0 2
RETURN R0 1
)");

    // of course if the right hand side of 'and' is 'true', we still need to actually evaluate the left hand side
    CHECK_EQ("\n" + compileFunction0("local a = true if b and a then return 1 end"), R"(
GETIMPORT R0 1 [b]
JUMPIFNOT R0 L0
LOADN R0 1
RETURN R0 1
L0: RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = true if b and a then return 1 else return 2 end"), R"(
GETIMPORT R0 1 [b]
JUMPIFNOT R0 L0
LOADN R0 1
RETURN R0 1
L0: LOADN R0 2
RETURN R0 1
)");

    // also even if we eliminate the branch, we still need to compute side effects
    CHECK_EQ("\n" + compileFunction0("local a = false if b.test and a then return 1 end"), R"(
GETIMPORT R0 2 [b.test]
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction0("local a = false if b.test and a then return 1 else return 2 end"), R"(
GETIMPORT R0 2 [b.test]
LOADN R0 2
RETURN R0 1
)");
}

TEST_CASE("ArithRevK")
{
    // - and / have special optimized form for reverse constants; in absence of type information, we can't optimize other ops
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x: number = unknown
return 2 + x, 2 - x, 2 * x, 2 / x, 2 % x, 2 // x, 2 ^ x
)"),
        R"(
GETIMPORT R0 1 [unknown]
LOADN R2 2
ADD R1 R2 R0
SUBRK R2 K2 [2] R0
LOADN R4 2
MUL R3 R4 R0
DIVRK R4 K2 [2] R0
LOADN R6 2
MOD R5 R6 R0
LOADN R7 2
IDIV R6 R7 R0
LOADN R8 2
POW R7 R8 R0
RETURN R1 7
)"
    );

    // the same code with type information can optimize commutative operators (+ and *) as well
    // other operators are not important enough to optimize reverse constant forms for
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x: number = unknown
return 2 + x, 2 - x, 2 * x, 2 / x, 2 % x, 2 // x, 2 ^ x
)",
                   0,
                   2,
                   1
               ),
        R"(
GETIMPORT R0 1 [unknown]
ADDK R1 R0 K2 [2]
SUBRK R2 K2 [2] R0
MULK R3 R0 K2 [2]
DIVRK R4 K2 [2] R0
LOADN R6 2
MOD R5 R6 R0
LOADN R7 2
IDIV R6 R7 R0
LOADN R8 2
POW R7 R8 R0
RETURN R1 7
)"
    );
}

TEST_CASE("VectorArithRevK")
{
    // / has special optimized form for reverse constants; in absence of type information, we can't optimize other ops
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local x: vector = ...
return 2 * x, 2 / x, 2 // x
)"),
        R"(
GETVARARGS R0 1
LOADN R2 2
MUL R1 R2 R0
DIVRK R2 K0 [2] R0
LOADN R4 2
IDIV R3 R4 R0
RETURN R1 3
)"
    );

    // the same code with type information can optimize commutative operator * as well
    // other operators are not important enough to optimize reverse constant forms for
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x: vector = ...
return 2 * x, 2 / x, 2 // x
)",
                   0,
                   2,
                   1
               ),
        R"(
GETVARARGS R0 1
MULK R1 R0 K0 [2]
DIVRK R2 K0 [2] R0
LOADN R4 2
IDIV R3 R4 R0
RETURN R1 3
)"
    );

    // vector components resolve to numbers which also allows reverse or transposed operations
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local x: vector = ...
return 2 + x.x, 2 - x.x, 2 * x.x, 2 / x.x, 2 + x.Y, 2 - x.Y, 2 * x.Y, 2 / x.Y
)",
                   0,
                   2,
                   1
               ),
        R"(
GETVARARGS R0 1
GETTABLEKS R2 R0 K1 ['x']
ADDK R1 R2 K0 [2]
GETTABLEKS R3 R0 K1 ['x']
SUBRK R2 K0 [2] R3
GETTABLEKS R4 R0 K1 ['x']
MULK R3 R4 K0 [2]
GETTABLEKS R5 R0 K1 ['x']
DIVRK R4 K0 [2] R5
GETTABLEKS R6 R0 K2 ['Y']
ADDK R5 R6 K0 [2]
GETTABLEKS R7 R0 K2 ['Y']
SUBRK R6 K0 [2] R7
GETTABLEKS R8 R0 K2 ['Y']
MULK R7 R8 K0 [2]
GETTABLEKS R9 R0 K2 ['Y']
DIVRK R8 K0 [2] R9
RETURN R1 8
)"
    );
}

TEST_CASE("NumericLoopTypeRevk")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
for i = 1,10 do
    local a = i * 2
    local b = 3 * i
    local c = i + 2
    local d = 3 + i
    print(a, b, c, d)
end
)",
                   0,
                   2,
                   1
               ),
        R"(
LOADN R2 1
LOADN R0 10
LOADN R1 1
FORNPREP R0 L1
L0: MULK R3 R2 K0 [2]
MULK R4 R2 K1 [3]
ADDK R5 R2 K0 [2]
ADDK R6 R2 K1 [3]
GETIMPORT R7 3 [print]
MOVE R8 R3
MOVE R9 R4
MOVE R10 R5
MOVE R11 R6
CALL R7 4 0
FORNLOOP R0 L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("ConstStringFolding")
{

    CHECK_EQ(
        "\n" + compileFunction(R"(return "" .. "")", 0, 2),
        R"(
LOADK R0 K0 ['']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(R"(return "a" .. "")", 0, 2),
        R"(
LOADK R0 K0 ['a']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(R"(return "" .. "a")", 0, 2),
        R"(
LOADK R0 K0 ['a']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(R"(local hello = "hello"; local world = "world"; return hello .. " " .. world)", 0, 2),
        R"(
LOADK R0 K0 ['hello world']
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a1 = "0123456789012345678901234567890123456789"
local a2 = a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1 .. a1
local a3 = a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2 .. a2
local a4 = a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3 .. a3
local a5 = a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4 .. a4
return a5
)",
                   0,
                   2
               ),
        R"(
LOADK R1 K0 ['01234567890123456789012345678901'...]
LOADK R2 K0 ['01234567890123456789012345678901'...]
LOADK R3 K0 ['01234567890123456789012345678901'...]
LOADK R4 K0 ['01234567890123456789012345678901'...]
LOADK R5 K0 ['01234567890123456789012345678901'...]
LOADK R6 K0 ['01234567890123456789012345678901'...]
LOADK R7 K0 ['01234567890123456789012345678901'...]
LOADK R8 K0 ['01234567890123456789012345678901'...]
LOADK R9 K0 ['01234567890123456789012345678901'...]
LOADK R10 K0 ['01234567890123456789012345678901'...]
CONCAT R0 R1 R10
MOVE R2 R0
MOVE R3 R0
MOVE R4 R0
MOVE R5 R0
MOVE R6 R0
MOVE R7 R0
MOVE R8 R0
MOVE R9 R0
MOVE R10 R0
MOVE R11 R0
CONCAT R1 R2 R11
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a1 = "0123456789012345678901234567890123456789"
local a2 = `{a1}{a1}{a1}{a1}{a1}{a1}{a1}{a1}{a1}{a1}`
local a3 = `{a2}{a2}{a2}{a2}{a2}{a2}{a2}{a2}{a2}{a2}`
local a4 = `{a3}{a3}{a3}{a3}{a3}{a3}{a3}{a3}{a3}{a3}`
local a5 = `{a4}{a4}{a4}{a4}{a4}{a4}{a4}{a4}{a4}{a4}`
return a5
)",
                   0,
                   2
               ),
        R"(
LOADK R0 K0 ['01234567890123456789012345678901'...]
NAMECALL R0 R0 K1 ['format']
CALL R0 1 1
LOADK R1 K2 ['%*%*%*%*%*%*%*%*%*%*']
MOVE R3 R0
MOVE R4 R0
MOVE R5 R0
MOVE R6 R0
MOVE R7 R0
MOVE R8 R0
MOVE R9 R0
MOVE R10 R0
MOVE R11 R0
MOVE R12 R0
NAMECALL R1 R1 K1 ['format']
CALL R1 11 1
RETURN R1 1
)"
    );
}

TEST_CASE("StringCharFolding")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local s1 = string.char(49, 50, 51, 52, 53, 54)
local s2 = string.char()
local s3 = string.char(0, 0, 0)
local s4 = string.char(49, 50, 0, 52, 53, 0)
return s1, s2, s3, s4
)",
                   0,
                   2
               ),
        R"(
LOADK R0 K0 ['123456']
LOADK R1 K1 ['']
LOADK R2 K2 ['\x00\x00\x00']
LOADK R3 K3 ['12\x0045\x00']
RETURN R0 4
)"
    );
}

TEST_CASE("StringSubFolding")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local s = "123456789"

return
    string.sub(s, 2, 4),
    string.sub(s, 7),
    string.sub(s, 7, 6),
    string.sub(s, 7, 7),
    string.sub(s, 0, 0),
    string.sub(s, -10, 10),
    string.sub(s, 1, 9),
    string.sub(s, -10, -20),
    string.sub(s, -1),
    string.sub(s, -4),
    string.sub(s, -6, -4)
)",
                   0,
                   2
               ),
        R"(
LOADK R0 K0 ['234']
LOADK R1 K1 ['789']
LOADK R2 K2 ['']
LOADK R3 K3 ['7']
LOADK R4 K2 ['']
LOADK R5 K4 ['123456789']
LOADK R6 K4 ['123456789']
LOADK R7 K2 ['']
LOADK R8 K5 ['9']
LOADK R9 K6 ['6789']
LOADK R10 K7 ['456']
RETURN R0 11
)"
    );
}

TEST_CASE("ClassDeclBasic")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        local class Point
            public x: number
            public y: number
        end
        print(Point)
    )";
    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
NEWCLASS R0 no_base K4 0 [class Point (public fields: 2, public methods: 1, private fields: 0, private methods: 0)]
GETGLOBAL R1 K5 ['print']
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)" == res0);
}

TEST_CASE("ClassDeclWithMethod")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        local class Point
            public x: number
            public y: number
            function magnitude(self)
                return self.x * self.x + self.y * self.y
            end
        end
        print(Point)
    )";
    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
GETTABLEKS R3 R0 K0 ['x']
GETTABLEKS R4 R0 K0 ['x']
MUL R2 R3 R4
GETTABLEKS R4 R0 K1 ['y']
GETTABLEKS R5 R0 K1 ['y']
MUL R3 R4 R5
ADD R1 R2 R3
RETURN R1 1
)" == res0);
    auto res1 = "\n" + compileFunction(source.c_str(), 1, 0, 0);
    CHECK(R"(
NEWCLASS R0 no_base K5 0 [class Point (public fields: 2, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 [public] ['magnitude']
GETGLOBAL R1 K6 ['print']
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)" == res1);
}

TEST_CASE("ClassDeclWithAmbiguousGlobal")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauUserDefinedClasses, true},
    };

    std::string source = R"(
        local class Point
            public x: number
            public y: number
            function print(self)
                print(`Point(x = {self.x}, y = {self.y})`)
            end
        end
        return { Point = Point }
    )";
    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
GETGLOBAL R1 K0 ['print']
LOADK R2 K1 ['Point(x = %*, y = %*)']
GETTABLEKS R4 R0 K2 ['x']
GETTABLEKS R5 R0 K3 ['y']
NAMECALL R2 R2 K4 ['format']
CALL R2 3 1
CALLFB R1 1 0 [0]
RETURN R0 0
)" == res0);
    auto res1 = "\n" + compileFunction(source.c_str(), 1, 0, 0);
    CHECK(res1 == R"(
NEWCLASS R0 no_base K5 0 [class Point (public fields: 2, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 [public] ['print']
DUPTABLE R1 6
LOADK R2 K0 ['Point']
SETTABLE R0 R1 R2
RETURN R1 1
)");
}

TEST_CASE("ClassDeclWithExplicitCtor")
{
    ScopedFastFlag sffs[] = {
        {FFlag::DebugLuauUserDefinedClasses, true},
    };

    std::string source = R"(
        local class Point
            public x: number
            public y: number
            function __init(self, x, y)
                self.x = x
                self.y = y
            end
        end
        return { Point = Point }
    )";

    CHECK_EQ("\n" + compileFunction(source.c_str(), 0, 0, 0), R"(
SETTABLEKS R1 R0 K0 ['x']
SETTABLEKS R2 R0 K1 ['y']
RETURN R0 0
)");

    CHECK_EQ("\n" + compileFunction(source.c_str(), 1, 0, 0), R"(
NEWCLASS R0 no_base K4 0 [class Point (public fields: 2, public methods: 1, private fields: 0, private methods: 0)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 [public] ['__init']
DUPTABLE R1 5
LOADK R2 K0 ['Point']
SETTABLE R0 R1 R2
RETURN R1 1
)");
}

TEST_CASE("ClassPrivateFieldRead")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private _x: number
            private _y: number
            function getX(self)
                return self._x
            end
            function getY(self)
                return self._y
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETPRIVATEFIELD R1 R0 U0 0 [instance]
RETURN R1 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
GETPRIVATEFIELD R1 R0 U0 1 [instance]
RETURN R1 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K4 0 [class Point (public fields: 0, public methods: 3, private fields: 2, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['getX']
NEWCLOSURE R1 P1
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['getY']
SETGLOBAL R0 K0 ['Point']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateFieldReadInExpression")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private _x: number
            private _y: number
            function magnitude(self)
                return self._x * self._x + self._y * self._y
            end
        end
        print(Point)
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETPRIVATEFIELD R3 R0 U0 0 [instance]
GETPRIVATEFIELD R4 R0 U0 0 [instance]
MUL R2 R3 R4
GETPRIVATEFIELD R4 R0 U0 1 [instance]
GETPRIVATEFIELD R5 R0 U0 1 [instance]
MUL R3 R4 R5
ADD R1 R2 R3
RETURN R1 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K3 0 [class Point (public fields: 0, public methods: 2, private fields: 2, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['magnitude']
SETGLOBAL R0 K0 ['Point']
GETGLOBAL R0 K4 ['print']
GETGLOBAL R1 K0 ['Point']
CALL R0 1 0
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateFieldSlotsDontCountPublicFields")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // Slot indices count just private fields
    std::string source = R"(
        class Account
            public owner: string
            private _balance: number
            public id: number
            private _pin: number
            function peek(self)
                return self.owner, self._balance, self.id, self._pin
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETTABLEKS R1 R0 K0 ['owner']
GETPRIVATEFIELD R2 R0 U0 0 [instance]
GETTABLEKS R3 R0 K1 ['id']
GETPRIVATEFIELD R4 R0 U0 1 [instance]
RETURN R1 4
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K5 0 [class Account (public fields: 2, public methods: 2, private fields: 2, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['peek']
SETGLOBAL R0 K0 ['Account']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateMethodAsValue")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // Private methods live on the class rather than the instance, so reading one sets the AUX
    // 'static' bit. Their slots are numbered independently of the instance fields.
    std::string source = R"(
        class C
            private function _first(self)
                return 0
            end
            private function _second(self)
                return 1
            end
            function pick(self)
                return self._first, self._second
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
GETPRIVATEFIELD R1 R0 U0 0 [static]
GETPRIVATEFIELD R2 R0 U0 1 [static]
RETURN R1 2
)");

    // A private member carries no name constant, so its NEWCLASSMEMBER AUX slot is 0 and the dump
    // shows constant 0 -- the class name -- rather than the member name.
    CHECK_EQ("\n" + bcb.dumpFunction(3), R"(
NEWCLASS R0 no_base K3 0 [class C (public fields: 0, public methods: 2, private fields: 0, private methods: 2)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 0 [private]
NEWCLOSURE R1 P1
NEWCLASSMEMBER R0 R1 1 [private]
NEWCLOSURE R1 P2
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['pick']
SETGLOBAL R0 K0 ['C']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateMethodCallDoesNotUseNamecall")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class C
            private _x: number
            private function _helper(self)
                return self._x
            end
            function get(self)
                return self:_helper()
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
GETPRIVATEFIELD R1 R0 U0 0 [static] [namecall]
CALL R1 1 -1
RETURN R1 -1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K3 0 [class C (public fields: 0, public methods: 2, private fields: 1, private methods: 1)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 0 [private]
NEWCLOSURE R1 P1
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['get']
SETGLOBAL R0 K0 ['C']
RETURN R0 0
)");
}

TEST_CASE("ClassMetamethodNamesAreNotPrivate")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // A single leading underscore marks a private member; '__' names are metamethods and stay
    // ordinary property accesses even inside a method body.
    std::string source = R"(
        class Point
            private _x: number
            function describe(self)
                return self.__tostring, self._x
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETTABLEKS R1 R0 K0 ['__tostring']
GETPRIVATEFIELD R2 R0 U0 0 [instance]
RETURN R1 2
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K3 0 [class Point (public fields: 0, public methods: 2, private fields: 1, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['describe']
SETGLOBAL R0 K0 ['Point']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateFieldInNestedClosure")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // Closures nested inside a method body are still class-method context, so a private read
    // through a captured 'self' compiles to GETPRIVATEFIELD.
    std::string source = R"(
        class Point
            private _x: number
            function makeGetter(self)
                return function()
                    return self._x
                end
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R0 U1
GETPRIVATEFIELD R0 R0 U0 0 [instance]
RETURN R0 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLOSURE R1 P0
CAPTURE UPVAL U0
CAPTURE VAL R0
RETURN R1 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K3 0 [class Point (public fields: 0, public methods: 2, private fields: 1, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['makeGetter']
SETGLOBAL R0 K0 ['Point']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateFieldOutsideClassBodyIsPlainIndex")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // An underscore-prefixed name only denotes a private member inside a class method body.
    std::string source = R"(
        class Point
            private _x: number
        end
        local function peek(p)
            return p._x
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETTABLEKS R1 R0 K0 ['_x']
RETURN R1 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K2 0 [class Point (public fields: 0, public methods: 1, private fields: 1, private methods: 0)]
SETGLOBAL R0 K0 ['Point']
NEWCLOSURE R0 P0
RETURN R0 0
)");
}

TEST_CASE("ClassUndeclaredPrivateFieldProducesError")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private _x: number
            function get(self)
                return self._y
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 0, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        std::string msg = e.what();
        CHECK(msg == "Attempt to access undefined private field");
    }
}

TEST_CASE("ClassUndeclaredPrivateFieldNotInlined")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private _x: number
            function get(self)
                local t = { _f = function() return 42 end }
                return t._f()
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 2, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        std::string msg = e.what();
        CHECK(msg == "Attempt to access undefined private field");
    }
}

TEST_CASE("ClassPrivateFieldDeclaredAfterUseProducesError")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // Private slots are computed before the class body is fully compiled, so a field declared after its use is still recognized.
    std::string source = R"(
        class Point
            function get(self)
                return self._x
            end
            private _x: number
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETPRIVATEFIELD R1 R0 U0 0 [instance]
RETURN R1 1
)");
}

TEST_CASE("ClassPrivateFieldAssignment")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private _x: number
            private _y: number
            function __init(self, x, y)
                self._x = x
                self._y = y
            end
        end

        local p = Point(3, 4)
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::CompileOptions options;
    options.optimizationLevel = 0;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
SETPRIVATEFIELD R1 R0 U0 0
SETPRIVATEFIELD R2 R0 U0 1
RETURN R0 0
)");


    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K2 0 [class Point (public fields: 0, public methods: 1, private fields: 2, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['__init']
SETGLOBAL R0 K0 ['Point']
GETGLOBAL R0 K0 ['Point']
LOADK R1 K3 [3]
LOADK R2 K4 [4]
CALL R0 2 1
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateFieldAssignmentFromPrivateField")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            private _x: number
            private _y: number
            function mirror(self)
                self._y = self._x
            end
        end
    )"),
        R"(
GETPRIVATEFIELD R1 R0 U0 0 [instance]
SETPRIVATEFIELD R1 R0 U0 1
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateFieldCompoundAssignment")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Counter
            private _n: number
            function bump(self)
                self._n += 1
            end
        end
    )"),
        R"(
GETPRIVATEFIELD R1 R0 U0 0 [instance]
ADDK R1 R1 K0 [1]
SETPRIVATEFIELD R1 R0 U0 0
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateFieldMultipleAssignment")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            private _x: number
            private _y: number
            function reset(self)
                self._x, self._y = 0, 0
            end
        end
    )"),
        R"(
LOADN R1 0
LOADN R2 0
SETPRIVATEFIELD R1 R0 U0 0
SETPRIVATEFIELD R2 R0 U0 1
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateFieldMultipleAssignmentConflict")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    // Make sure multiple assignemnt with private fields does operations in the correct order
    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            private _x: number
            function reassign(self, other)
                other, other._x = self, 1
            end
        end
    )"),
        R"(
MOVE R2 R0
LOADN R3 1
SETPRIVATEFIELD R3 R1 U0 0
MOVE R1 R2
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateFieldAssignmentInNestedClosure")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
        class Point
            private _x: number
            function makeSetter(self)
                return function(v)
                    self._x = v
                end
            end
        end
    )");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R1 U1
SETPRIVATEFIELD R0 R1 U0 0
RETURN R0 0
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLOSURE R1 P0
CAPTURE UPVAL U0
CAPTURE VAL R0
RETURN R1 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K3 0 [class Point (public fields: 0, public methods: 2, private fields: 1, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['makeSetter']
SETGLOBAL R0 K0 ['Point']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateFieldAssignmentOnOtherInstance")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            private _x: number
            function copyTo(self, other)
                other._x = self._x
            end
        end
    )"),
        R"(
GETPRIVATEFIELD R2 R0 U0 0 [instance]
SETPRIVATEFIELD R2 R1 U0 0
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateFieldAssignmentDeclaredAfterUse")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            function set(self, x)
                self._x = x
            end
            private _x: number
        end
    )"),
        R"(
SETPRIVATEFIELD R1 R0 U0 0
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateFieldAssignmentOutsideClassBodyIsPlainIndex")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            private _x: number
        end
        local function poke(p)
            p._x = 1
        end
    )"),
        R"(
LOADN R1 1
SETTABLEKS R1 R0 K0 ['_x']
RETURN R0 0
)"
    );
}

TEST_CASE("ClassMetamethodNameAssignmentIsNotPrivate")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
        class Point
            private _x: number
            function rig(self, f)
                self.__tostring = f
            end
        end
    )"),
        R"(
SETTABLEKS R1 R0 K0 ['__tostring']
RETURN R0 0
)"
    );
}

TEST_CASE("ClassPrivateMethodAssignmentProducesError")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private function _helper(self)
            end
            function rig(self, f)
                self._helper = f
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 0, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        CHECK(std::string(e.what()) == "Attempt to assign static field of a class");
    }
}

TEST_CASE("ClassUndeclaredPrivateFieldAssignmentProducesError")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            private _x: number
            function set(self, y)
                self._y = y
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 0, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        CHECK(std::string(e.what()) == "Attempt to access undefined private field");
    }
}

TEST_CASE("ClassPrivateFieldAssignmentWithNoPrivateMembersProducesError")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Point
            public x: number
            function set(self, y)
                self._y = y
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 0, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        CHECK(std::string(e.what()) == "Attempt to access undefined private field");
    }
}


TEST_CASE("ClassPrivateFieldIndexGlobal")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class C
            private _x
            function f(self)
                return string._x
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 1, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        CHECK(std::string(e.what()) == "Attempt to access private field of a global");
    }

    source = R"(
        class C
            private _x
            function f(self)
                return string._x.y
            end
        end
    )";

    try
    {
        compileFunction(source.c_str(), 0, 1, 0);
        FAIL("Expected compile error");
    }
    catch (const std::exception& e)
    {
        CHECK(std::string(e.what()) == "Attempt to access private field of a global");
    }
}


TEST_CASE("ClassConstructedInsidePrivateMethod")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class Vec
            private _x
            private _y

            private function _scaled(self, k)
                return Vec(self._x * k, self._y * k)
            end

            function __init(self, x, y)
                self._x = x
                self._y = y
            end

            function double(self)
                return self:_scaled(2)
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::compileOrThrow(bcb, source);

    // _scaled: the class name resolves to the captured class upvalue, so the construction inside a
    // private method is an ordinary call on that upvalue.
    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETGLOBAL R2 K0 ['Vec']
GETPRIVATEFIELD R4 R0 U0 0 [instance]
MUL R3 R4 R1
GETPRIVATEFIELD R5 R0 U0 1 [instance]
MUL R4 R5 R1
CALL R2 2 -1
RETURN R2 -1
)");

    // __init
    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
SETPRIVATEFIELD R1 R0 U0 0
SETPRIVATEFIELD R2 R0 U0 1
RETURN R0 0
)");

    // double: the private method is fetched as a private static member instead of via NAMECALL. CALL
    // passes R2 and R3 as the two arguments, and R3 holds the literal 2, so R2 is the 'self' slot that
    // NAMECALL would have filled by moving the object into ra+1 — GETPRIVATEFIELD only writes ra, so
    // nothing ever stores into R2.
    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
LOADN R3 2
GETPRIVATEFIELD R1 R0 U0 0 [static] [namecall]
CALL R1 2 -1
RETURN R1 -1
)");

    // main chunk: the class is built in a local that every method captures by reference, which is the
    // upvalue the private accesses above index through.
    CHECK_EQ("\n" + bcb.dumpFunction(3), R"(
NEWCLASS R0 no_base K3 0 [class Vec (public fields: 0, public methods: 2, private fields: 2, private methods: 1)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 0 [private]
NEWCLOSURE R1 P1
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['__init']
NEWCLOSURE R1 P2
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['double']
SETGLOBAL R0 K0 ['Vec']
RETURN R0 0
)");
}

TEST_CASE("ClassPrivateStaticMethodNamecallOnClassObject")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
        class StaticNamecall
            private _x

            private function _receiver(receiver)
                return receiver
            end

            function __init(self, x)
                self._x = x
            end

            function staticReceiver(self)
                return StaticNamecall:_receiver()
            end
        end
    )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);

    Luau::compileOrThrow(bcb, source);

    // _receiver: it touches no private field and does not name its own class, so it captures nothing.
    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
RETURN R0 1
)");

    // __init
    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
SETPRIVATEFIELD R1 R0 U0 0
RETURN R0 0
)");

    // staticReceiver: the receiver of the namecall is the class object, which lives in an upvalue rather
    // than a local, so it is computed into the call's base register R1 — the same register
    // GETPRIVATEFIELD writes the callee into. The instance form (self:_method()) instead uses the
    // receiver's own local register as the source and so does not alias the callee register.
    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
GETGLOBAL R1 K0 ['StaticNamecall']
GETPRIVATEFIELD R1 R1 U0 0 [static] [namecall]
CALL R1 1 -1
RETURN R1 -1
)");

    // main chunk
    CHECK_EQ("\n" + bcb.dumpFunction(3), R"(
NEWCLASS R0 no_base K4 0 [class StaticNamecall (public fields: 0, public methods: 2, private fields: 1, private methods: 1)]
DUPCLOSURE R1 K1 ['_receiver']
NEWCLASSMEMBER R0 R1 0 [private]
NEWCLOSURE R1 P1
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['__init']
NEWCLOSURE R1 P2
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['staticReceiver']
SETGLOBAL R0 K0 ['StaticNamecall']
RETURN R0 0
)");
}

TEST_CASE("NoInline")
{
    ScopedFastFlag noInline{FFlag::LuauNoInline, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
@noinline
local function foo()
    return 42
end

local x = foo()
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
CALL R1 0 1
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
@noinline
local function foo(a, b, c)
    if a then
        return b
    else
        return c
    end
end

local x = foo(true, 5, math.random())
return x
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['foo']
MOVE R1 R0
LOADB R2 1
LOADN R3 5
GETIMPORT R4 3 [math.random]
CALL R4 0 -1
CALL R1 -1 1
RETURN R1 1
)"
    );
}

TEST_CASE("FoldConstTableProps")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { hello = "world" }
return t.hello
    )",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADK R1 K1 ['world']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { hello = "world" }
return t["hello"]
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADK R1 K1 ['world']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1, green = 2, blue = 3}

return color.red, color["green"], color.blue
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 6
LOADN R1 1
LOADN R2 2
LOADN R3 3
RETURN R1 3
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1, green = 2, blue = 3}

return color.red + color.green + color.blue
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 6
LOADN R1 6
RETURN R1 1
)"
    );

    // color is no longer constant after assignment
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color.blue = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADN R1 3
SETTABLEKS R1 R0 K3 ['blue']
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // color is no longer constant after assignment (this could be optimized in future work)
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color["red"] = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
LOADN R1 3
SETTABLEKS R1 R0 K0 ['red']
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // color is no longer constant after assignment, even with nested lookup
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1, blue = {}}
color["blue"]["red"] = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 3
NEWTABLE R1 0 0
SETTABLEKS R1 R0 K2 ['blue']
GETTABLEKS R1 R0 K2 ['blue']
LOADN R2 3
SETTABLEKS R2 R1 K0 ['red']
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // color is marked as non-constant, so we lose a constant folding opportunity
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color[color.red] = 3
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
GETTABLEKS R1 R0 K0 ['red']
LOADN R2 3
SETTABLE R2 R0 R1
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // function calls might mutate arguments
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local color = {red = 1}
id(color)
return color.red
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
MOVE R2 R0
MOVE R3 R1
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['red']
RETURN R2 1
)"
    );

    // function calls on props don't mutate the table itself
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local color = {red = 1}
id(color.red)
return color.red
)",
                   1,
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
MOVE R2 R0
LOADN R3 1
CALL R2 1 0
LOADN R2 1
RETURN R2 1
)"
    );

    // if nested table folding is supported, it's important to find individual key escapes
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { inner = { x = 1 } }
id(t.inner)
return t.inner.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 2
DUPTABLE R2 5
SETTABLEKS R2 R1 K1 ['inner']
MOVE R2 R0
GETTABLEKS R3 R1 K1 ['inner']
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['inner']
GETTABLEKS R2 R2 K3 ['x']
RETURN R2 1
)"
    );

    // method call implicitly escapes a table through self argument
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local color = {red = 1}
color:test()
return color.red
)",
                   0,
                   1
               ),
        R"(
DUPTABLE R0 2
NAMECALL R1 R0 K3 ['test']
CALL R1 1 0
GETTABLEKS R1 R0 K0 ['red']
RETURN R1 1
)"
    );

    // table used as a key in another table that escapes allows mutation through iteration
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { x = 1 }
local u = { [t] = true }
id(u)
return t.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
NEWTABLE R2 1 0
LOADB R3 1
SETTABLE R3 R2 R1
MOVE R3 R0
MOVE R4 R2
CALL R3 1 0
GETTABLEKS R3 R1 K1 ['x']
RETURN R3 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { x = 1 }
u[t] = 100
id(u)
return t.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
GETIMPORT R2 5 [u]
LOADN R3 100
SETTABLE R3 R2 R1
MOVE R2 R0
GETIMPORT R3 5 [u]
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['x']
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function id(x) return x end
local t = { x = 1 }
u[t] += 100
id(u)
return t.x
)",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['id']
DUPTABLE R1 3
GETIMPORT R2 5 [u]
GETTABLE R3 R2 R1
ADDK R3 R3 K6 [100]
SETTABLE R3 R2 R1
MOVE R2 R0
GETIMPORT R3 5 [u]
CALL R2 1 0
GETTABLEKS R2 R1 K1 ['x']
RETURN R2 1
)"
    );

    // empty key name is used
    CHECK_EQ(
        "\n" + compileFunction0(
                   R"(
local t = {[""] = 1}
return t[""]
)"
               ),
        R"(
NEWTABLE R0 1 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['']
GETTABLEKS R1 R0 K0 ['']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {a = 1, ["a"] = 2}
return t.a
)"),
        R"(
NEWTABLE R0 2 0
LOADN R1 1
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 2
SETTABLEKS R1 R0 K0 ['a']
GETTABLEKS R1 R0 K0 ['a']
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {["a"] = 5, ["a\0"] = 2}
return t.a - t["a\0"]
)"),
        R"(
NEWTABLE R0 2 0
LOADN R1 5
SETTABLEKS R1 R0 K0 ['a']
LOADN R1 2
SETTABLEKS R1 R0 K1 ['a\x00']
LOADN R1 3
RETURN R1 1
)"
    );

    ScopedFastFlag luauCompileTableFoldFix{FFlag::LuauCompileTableFoldFix, true};

    // table used in a binary expression can escape through a metamethod
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local unknown = ...
local t = { a = 4 }
local x = unknown + t
return t.a
)"),
        R"(
GETVARARGS R0 1
DUPTABLE R1 2
ADD R2 R0 R1
GETTABLEKS R3 R1 K0 ['a']
RETURN R3 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local unknown = ...
local t = { a = 4 }
unknown += t
return t.a
)"),
        R"(
GETVARARGS R0 1
DUPTABLE R1 2
ADD R0 R0 R1
GETTABLEKS R2 R1 K0 ['a']
RETURN R2 1
)"
    );

    // Some of the metamethods will not be called on a constant table
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local unknown = ...
local t = { a = 4 }
local x = unknown > t
return t.a
)"),
        R"(
GETVARARGS R0 1
DUPTABLE R1 2
JUMPIFLT R1 R0 L0
LOADB R2 0 +1
L0: LOADB R2 1
L1: LOADN R3 4
RETURN R3 1
)"
    );

    // table used as a key can escape through a metamethod
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local unknown = ...
local t = { a = 4 }
local x = unknown[t]
return t.a
)"),
        R"(
GETVARARGS R0 1
DUPTABLE R1 2
GETTABLE R2 R0 R1
GETTABLEKS R3 R1 K0 ['a']
RETURN R3 1
)"
    );
}

TEST_CASE("FoldConstTablePropsOrAnd")
{
    // handle 'or'
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 1, b = 2 }
return t.a or t.b
)"),
        R"(
DUPTABLE R0 4
LOADN R1 1
RETURN R1 1
)"
    );

    // handle 'and'
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 1, b = 2 }
return t.a and t.b
)"),
        R"(
DUPTABLE R0 4
LOADN R1 2
RETURN R1 1
)"
    );

    // or with falsy left
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = false, b = 42 }
return t.a or t.b
)"),
        R"(
DUPTABLE R0 4
LOADN R1 42
RETURN R1 1
)"
    );

    // and with falsy left
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = nil, b = 42 }
return t.a and t.b
)"),
        R"(
DUPTABLE R0 4
LOADNIL R1
RETURN R1 1
)"
    );

    // nested
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = nil, b = false, c = 99 }
return t.a or t.b or t.c
)"),
        R"(
DUPTABLE R0 6
LOADN R1 99
RETURN R1 1
)"
    );
}

TEST_CASE("FoldConstTableTrackConstantRecords")
{
    ScopedFastFlag luauCompileConstantRecordFix{FFlag::LuauCompileConstantRecordFix, true};

    // Invalidate table constant records
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local result
for i = 1, 2 do
    result = if i == 2 then {} else nil
end
print(result)
)",
                   0,
                   2
               ),
        R"(
LOADNIL R0
LOADNIL R0
NEWTABLE R0 0 0
GETIMPORT R1 1 [print]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local result
for i = 1, 2 do
    result = if i == 1 then 123 else {}
end
assert(type(result) == "table")
)",
                   0,
                   2
               ),
        R"(
LOADNIL R0
LOADN R0 123
NEWTABLE R0 0 0
FASTCALL1 40 R0 L0
MOVE R4 R0
GETIMPORT R3 1 [type]
CALL R3 1 1
L0: JUMPXEQKS R3 K2 L1 ['table']
LOADB R2 0 +1
L1: LOADB R2 1
L2: FASTCALL1 1 R2 L3
GETIMPORT R1 4 [assert]
CALL R1 1 0
L3: RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(o) return o end
local function g(on) print(on, f(if on then {flag=true} else nil)) end
g(false)
g(true)
)",
                   2,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['f']
DUPCLOSURE R1 K1 ['g']
GETIMPORT R2 3 [print]
LOADB R3 0
LOADNIL R4
CALL R2 2 0
GETIMPORT R2 3 [print]
LOADB R3 1
DUPTABLE R4 6
CALL R2 2 0
RETURN R0 0
)"
    );

    // Clear stale values affecting cost model
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function h(x) return x end
local function f(n)
    print(n)
    local r = 0
    for i = 1, 2 do
        if i == 1 then r += h(n) else r += h(123) end
    end
    return r
end
local function g(n) return f(n) end
)",
                   2,
                   2
               ),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
CALLFB R1 1 1 [0]
RETURN R1 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(n)
    local r = 0
    for i = 1, 2 do
        -- iteration count should not get stuck to 123, preventing inlining
        for j = 1, if i == 1 then n else 123 do
            r += j
        end
    end
    return r
end
local function g(n) return f(n) end
)",
                   1,
                   2
               ),
        R"(
LOADN R1 0
LOADN R4 1
MOVE R2 R0
LOADN R3 1
FORNPREP R2 L1
L0: ADD R1 R1 R4
FORNLOOP R2 L0
L1: LOADN R4 1
LOADN R2 123
LOADN R3 1
FORNPREP R2 L3
L2: ADD R1 R1 R4
FORNLOOP R2 L2
L3: RETURN R1 1
)"
    );

    // Only the first call should get inlined
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function f(short, x)
    return if short then 123 else
        math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
        math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x) +
        math.sin(x) + math.sin(x) + math.sin(x) + math.sin(x)
end

local a = f(true, x)
local b = f(false, x)
return a, b
)",
                   1,
                   2
               ),
        R"(
DUPCLOSURE R0 K0 ['f']
GETIMPORT R2 2 [x]
LOADN R1 123
MOVE R2 R0
LOADB R3 0
GETIMPORT R4 2 [x]
CALL R2 2 1
RETURN R1 2
)"
    );
}

// We do not optimize these as tracking escapes through returns is challenging
TEST_CASE("FoldConstTablePropsReturnLocal")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = { a = 1, b = 2 }
print(t.a + t.b)
return t
)"),
        R"(
DUPTABLE R0 4
GETIMPORT R1 6 [print]
GETTABLEKS R3 R0 K0 ['a']
GETTABLEKS R4 R0 K2 ['b']
ADD R2 R3 R4
CALL R1 1 0
RETURN R0 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local function foo()
    local t = { a = 1, b = 2 }
    print(t.a + t.b)
    return t
end
return foo()
)"),
        R"(
DUPTABLE R0 4
GETIMPORT R1 6 [print]
GETTABLEKS R3 R0 K0 ['a']
GETTABLEKS R4 R0 K2 ['b']
ADD R2 R3 R4
CALLFB R1 1 0 [0]
RETURN R0 1
)"
    );
}

TEST_CASE("FoldConstTablePropsReturnUpvalue")
{
    // returning a table is an 'escape' if we also provide a separate way of observing the same table
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local t = { x = 1 }
local function get() return t.x end
return t, get
)",
                   0
               ),
        R"(
GETUPVAL R0 U0
GETTABLEKS R0 R0 K0 ['x']
RETURN R0 1
)"
    );

    // same pattern inside a nested function scope
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function make()
    local t = { x = 1 }
    local function get() return t.x end
    return t, get
end
return make()
)",
                   0
               ),
        R"(
GETUPVAL R0 U0
GETTABLEKS R0 R0 K0 ['x']
RETURN R0 1
)"
    );
}

TEST_CASE("TableFastcall")
{
    ScopedFastFlag luauTableBuiltins{FFlag::LuauCompileTableBuiltinsCreateClear, true};

    // table.create with 1 arg
    CHECK_EQ(
        "\n" + compileFunction0(R"(
return table.create(42)
)"),
        R"(
LOADN R1 42
FASTCALL1 133 R1 L0
GETIMPORT R0 2 [table.create]
CALL R0 1 -1
L0: RETURN R0 -1
)"
    );

    // table.create with 2 args
    CHECK_EQ(
        "\n" + compileFunction0(R"(
return table.create(10, 0)
)"),
        R"(
LOADN R1 10
FASTCALL2K 133 R1 K0 L0 [0]
LOADK R2 K0 [0]
GETIMPORT R0 3 [table.create]
CALL R0 2 -1
L0: RETURN R0 -1
)"
    );

    // table.clear with 1 arg
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local t = {}
table.clear(t)
)"),
        R"(
NEWTABLE R0 0 0
FASTCALL1 134 R0 L0
MOVE R2 R0
GETIMPORT R1 2 [table.clear]
CALL R1 1 0
L0: RETURN R0 0
)"
    );
}

TEST_CASE("ExportLocalBytecode")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauOptimizeExportTable, true}};

    // basic exported local: value is stored into the export table, then table is frozen and returned
    CHECK_EQ(
        "\n" + compileFunction0("export local x = 5"),
        R"(
DUPTABLE R0 2
GETIMPORT R1 5 [table.freeze]
MOVE R2 R0
CALL R1 1 1
RETURN R1 1
)"
    );

    // multiple exported locals are all stored into the same export table
    CHECK_EQ(
        "\n" + compileFunction0("export local x = 5\nexport local y = 10"),
        R"(
DUPTABLE R0 4
GETIMPORT R1 7 [table.freeze]
MOVE R2 R0
CALL R1 1 1
RETURN R1 1
)"
    );

    // reassigning an exported local updates the export table
    CHECK_EQ(
        "\n" + compileFunction0("export local x = 5\nx = 10"),
        R"(
LOADN R0 5
DUPTABLE R1 1
SETTABLEKS R0 R1 K0 ['x']
LOADN R2 10
SETTABLEKS R2 R1 K0 ['x']
GETIMPORT R2 4 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction("export function t() end\n t()", 1),
        R"(
DUPCLOSURE R0 K2 ['t']
MOVE R1 R0
CALL R1 0 0
DUPTABLE R1 1
SETTABLEKS R0 R1 K0 ['t']
GETIMPORT R2 5 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );
}

TEST_CASE("ExportLocalBytecodeManyExports")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauOptimizeExportTable, true}};

    // 33 exports exceeds TableShape::kMaxLength (32), so DUPTABLE cannot be used and we fall back to NEWTABLE
    // All 33 constant-exported locals must still be written via SETTABLEKS
    std::string source;
    for (int i = 0; i < 33; i++)
        source += "export local v" + std::to_string(i) + " = " + std::to_string(i) + "\n";

    std::string result = compileFunction0(source.c_str());
    CHECK(result.find("NEWTABLE") != std::string::npos);
    CHECK(result.find("DUPTABLE") == std::string::npos);

    // Every exported local must be present in the returned table
    size_t settableksCount = 0;
    size_t pos = 0;
    while ((pos = result.find("SETTABLEKS", pos)) != std::string::npos)
    {
        ++settableksCount;
        ++pos;
    }
    CHECK_EQ(settableksCount, 33u);
}

TEST_CASE("ExportSyntaxRegression")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    // this used to ICE the compiler due to mishandling of export lookups, and StatIn expecting three allocated registers
    CHECK_NOTHROW(compileFunction0(R"(
        export function test()
            for _ in test, _ do
            end
        end

        export function test2()
            for _ in _,test2 do
            end
        end

        export local test3 = function()
           for _ in _, test3 do
           end
        end
    )"));
}

TEST_CASE("ExportSyntaxRegression2")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}};

    CHECK_NOTHROW(compileFunction0(R"(
-- 130 top-level locals push regTop past 127 before the export table is lazily allocated
local a1, a2, a3, a4, a5, a6, a7, a8, a9, a10 = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10
local a11, a12, a13, a14, a15, a16, a17, a18, a19, a20 = 11, 12, 13, 14, 15, 16, 17, 18, 19, 20
local a21, a22, a23, a24, a25, a26, a27, a28, a29, a30 = 21, 22, 23, 24, 25, 26, 27, 28, 29, 30
local a31, a32, a33, a34, a35, a36, a37, a38, a39, a40 = 31, 32, 33, 34, 35, 36, 37, 38, 39, 40
local a41, a42, a43, a44, a45, a46, a47, a48, a49, a50 = 41, 42, 43, 44, 45, 46, 47, 48, 49, 50
local a51, a52, a53, a54, a55, a56, a57, a58, a59, a60 = 51, 52, 53, 54, 55, 56, 57, 58, 59, 60
local a61, a62, a63, a64, a65, a66, a67, a68, a69, a70 = 61, 62, 63, 64, 65, 66, 67, 68, 69, 70
local a71, a72, a73, a74, a75, a76, a77, a78, a79, a80 = 71, 72, 73, 74, 75, 76, 77, 78, 79, 80
local a81, a82, a83, a84, a85, a86, a87, a88, a89, a90 = 81, 82, 83, 84, 85, 86, 87, 88, 89, 90
local a91, a92, a93, a94, a95, a96, a97, a98, a99, a100 = 91, 92, 93, 94, 95, 96, 97, 98, 99, 100
local a101, a102, a103, a104, a105, a106, a107, a108, a109, a110 = 101, 102, 103, 104, 105, 106, 107, 108, 109, 110
local a111, a112, a113, a114, a115, a116, a117, a118, a119, a120 = 111, 112, 113, 114, 115, 116, 117, 118, 119, 120
local a121, a122, a123, a124, a125, a126, a127, a128, a129, a130 = 121, 122, 123, 124, 125, 126, 127, 128, 129, 130

-- a1 is mutable (written below), so this is not folded into the constant export shape
export local first = a1

-- every local is written after the export, so none are constant and all stay live past it
a1, a2, a3, a4, a5, a6, a7, a8, a9, a10 = a1 + 1, a2 + 1, a3 + 1, a4 + 1, a5 + 1, a6 + 1, a7 + 1, a8 + 1, a9 + 1, a10 + 1
a11, a12, a13, a14, a15, a16, a17, a18, a19, a20 = a11 + 1, a12 + 1, a13 + 1, a14 + 1, a15 + 1, a16 + 1, a17 + 1, a18 + 1, a19 + 1, a20 + 1
a21, a22, a23, a24, a25, a26, a27, a28, a29, a30 = a21 + 1, a22 + 1, a23 + 1, a24 + 1, a25 + 1, a26 + 1, a27 + 1, a28 + 1, a29 + 1, a30 + 1
a31, a32, a33, a34, a35, a36, a37, a38, a39, a40 = a31 + 1, a32 + 1, a33 + 1, a34 + 1, a35 + 1, a36 + 1, a37 + 1, a38 + 1, a39 + 1, a40 + 1
a41, a42, a43, a44, a45, a46, a47, a48, a49, a50 = a41 + 1, a42 + 1, a43 + 1, a44 + 1, a45 + 1, a46 + 1, a47 + 1, a48 + 1, a49 + 1, a50 + 1
a51, a52, a53, a54, a55, a56, a57, a58, a59, a60 = a51 + 1, a52 + 1, a53 + 1, a54 + 1, a55 + 1, a56 + 1, a57 + 1, a58 + 1, a59 + 1, a60 + 1
a61, a62, a63, a64, a65, a66, a67, a68, a69, a70 = a61 + 1, a62 + 1, a63 + 1, a64 + 1, a65 + 1, a66 + 1, a67 + 1, a68 + 1, a69 + 1, a70 + 1
a71, a72, a73, a74, a75, a76, a77, a78, a79, a80 = a71 + 1, a72 + 1, a73 + 1, a74 + 1, a75 + 1, a76 + 1, a77 + 1, a78 + 1, a79 + 1, a80 + 1
a81, a82, a83, a84, a85, a86, a87, a88, a89, a90 = a81 + 1, a82 + 1, a83 + 1, a84 + 1, a85 + 1, a86 + 1, a87 + 1, a88 + 1, a89 + 1, a90 + 1
a91, a92, a93, a94, a95, a96, a97, a98, a99, a100 = a91 + 1, a92 + 1, a93 + 1, a94 + 1, a95 + 1, a96 + 1, a97 + 1, a98 + 1, a99 + 1, a100 + 1
a101, a102, a103, a104, a105, a106, a107, a108, a109, a110 = a101 + 1, a102 + 1, a103 + 1, a104 + 1, a105 + 1, a106 + 1, a107 + 1, a108 + 1, a109 + 1, a110 + 1
a111, a112, a113, a114, a115, a116, a117, a118, a119, a120 = a111 + 1, a112 + 1, a113 + 1, a114 + 1, a115 + 1, a116 + 1, a117 + 1, a118 + 1, a119 + 1, a120 + 1
a121, a122, a123, a124, a125, a126, a127, a128, a129, a130 = a121 + 1, a122 + 1, a123 + 1, a124 + 1, a125 + 1, a126 + 1, a127 + 1, a128 + 1, a129 + 1, a130 + 1

export function getFirst()
    assert(first == 1)
    return first
end
    )"));
}

TEST_CASE("ExportTypeOnlyNoReturnEmitsEmptyTable")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportedTypesParticipateInScc, true}};

    // A type-only export module with no return implicitly returns a frozen empty table
    CHECK_EQ(
        "\n" + compileFunction0("export type Foo = { x: number }"),
        R"(
NEWTABLE R0 0 0
GETIMPORT R1 2 [table.freeze]
MOVE R2 R0
CALL R1 1 1
RETURN R1 1
)"
    );
}

TEST_CASE("ExportTypeOnlyWithReturnDoesNotEmitEmptyTable")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExportValueSyntax, true}, {FFlag::LuauExportedTypesParticipateInScc, true}};

    // A type-only export module with an explicit return uses the return as-is
    CHECK_EQ(
        "\n" + compileFunction0("export type Foo = { x: number }\nreturn {}"),
        R"(
NEWTABLE R0 0 0
RETURN R0 1
)"
    );
}

/**
 * This was introduced as a regression test to ensure that the LBC_CONSTANT_*
 * values do not incidentally change.
 */
TEST_CASE("LBCConstantRegressionTest")
{
    CHECK_EQ(LBC_CONSTANT_NIL, 0);
    CHECK_EQ(LBC_CONSTANT_BOOLEAN, 1);
    CHECK_EQ(LBC_CONSTANT_NUMBER, 2);
    CHECK_EQ(LBC_CONSTANT_STRING, 3);
    CHECK_EQ(LBC_CONSTANT_IMPORT, 4);
    CHECK_EQ(LBC_CONSTANT_TABLE, 5);
    CHECK_EQ(LBC_CONSTANT_CLOSURE, 6);
    CHECK_EQ(LBC_CONSTANT_VECTOR, 7);
    CHECK_EQ(LBC_CONSTANT_TABLE_WITH_CONSTANTS, 8);
    CHECK_EQ(LBC_CONSTANT_INTEGER_DEPRECATED, 9);
    CHECK_EQ(LBC_CONSTANT_CLASS_SHAPE, 10);
    CHECK_EQ(LBC_CONSTANT_VECTORD, 11);

    CHECK_EQ(LBC_CONSTANT__COUNT, 12);
}

TEST_CASE("ExportClass")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::DebugLuauUserDefinedClasses, true},
    };

    CHECK_EQ(
        "\n" + compileFunction0(R"(
export class Point
    public x: number
    public y: number
end
)"),
        R"(
NEWTABLE R1 0 0
NEWCLASS R0 no_base K4 0 [class Point (public fields: 2, public methods: 1, private fields: 0, private methods: 0)]
SETTABLEKS R0 R1 K0 ['Point']
GETIMPORT R2 7 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
export class Point
    public x: number
    public y: number

    function getX(self)
        return self.x
    end

    function getY(self)
        return self.y
    end
end
)",
                   2
               ),
        R"(
NEWTABLE R1 0 0
NEWCLASS R0 no_base K8 0 [class Point (public fields: 2, public methods: 3, private fields: 0, private methods: 0)]
DUPCLOSURE R2 K3 ['getX']
NEWCLASSMEMBER R0 R2 [public] ['getX']
DUPCLOSURE R2 K5 ['getY']
NEWCLASSMEMBER R0 R2 [public] ['getY']
SETTABLEKS R0 R1 K0 ['Point']
GETIMPORT R2 11 [table.freeze]
MOVE R3 R1
CALL R2 1 1
RETURN R2 1
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
export class Point
    public x: number
    public y: number
end

local p = Point {x = 1, y = 2}
)",
                   0,
                   2
               ),
        R"(
NEWTABLE R1 0 0
NEWCLASS R0 no_base K4 0 [class Point (public fields: 2, public methods: 1, private fields: 0, private methods: 0)]
MOVE R2 R0
CONSTRUCT R3 R2 slot 0
FINCONSTRUCT R3 L0
CALL R2 1 1
L0: SETTABLEKS R0 R1 K0 ['Point']
GETIMPORT R3 10 [table.freeze]
MOVE R4 R1
CALL R3 1 1
RETURN R3 1
)"
    );
}

TEST_CASE("VectorOptionsDefault")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Constants);

    Luau::CompileOptions opts;
    opts.optimizationLevel = 2;
    Luau::compileOrThrow(bcb, "return vector.create(1, 1/2^32, 1/2^256)", opts);

    CHECK_EQ(
        "\n" + bcb.dumpFunction(0),
        R"(
K0: 1, 2.32830644e-10, 0
LOADK R0 K0 [1, 2.32830644e-10, 0]
RETURN R0 1
)"
    );
}

TEST_CASE("VectorOptionsDouble")
{
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Constants);

    Luau::CompileOptions opts;
    opts.optimizationLevel = 2;
    opts.vectorPrecision = 1;
    Luau::compileOrThrow(bcb, "return vector.create(1, 1/2^32, 1/2^256)", opts);

    CHECK_EQ(
        "\n" + bcb.dumpFunction(0),
        R"(
K0: 1, 2.3283064365386963e-10, 8.6361685550944446e-78
LOADK R0 K0 [1, 2.3283064365386963e-10, 8.6361685550944446e-78]
RETURN R0 1
)"
    );
}

TEST_CASE("ClassInheritanceBasic")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
local open class Animal
    public species: string
end

local class Cat extends Animal
    public breed: string
end

print(Cat)
    )";

    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
NEWCLASS R0 no_base K3 1 [class Animal (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
NEWCLASS R1 R0 K6 0 [class Cat (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
GETGLOBAL R2 K7 ['print']
MOVE R3 R1
CALL R2 1 0
RETURN R0 0
)" == res0);
}

TEST_CASE("ClassInheritanceWithMethods")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
local open class Animal
    public species: string

    function live(self)
        return "I am alive"
    end
end

local class Cat extends Animal
    public breed: string

    function describe(self)
        return self.breed
    end
end

print(Cat)
    )";

    // Function 0: Animal.live
    auto res0 = "\n" + compileFunction(source.c_str(), 0, 0, 0);
    CHECK(R"(
LOADK R1 K0 ['I am alive']
RETURN R1 1
)" == res0);

    // Function 1: Cat.describe
    auto res1 = "\n" + compileFunction(source.c_str(), 1, 0, 0);
    CHECK(R"(
GETTABLEKS R1 R0 K0 ['breed']
RETURN R1 1
)" == res1);

    // Function 2: main chunk
    auto res2 = "\n" + compileFunction(source.c_str(), 2, 0, 0);
    CHECK(R"(
NEWCLASS R0 no_base K4 1 [class Animal (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R1 P0
NEWCLASSMEMBER R0 R1 [public] ['live']
NEWCLASS R1 R0 K8 0 [class Cat (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R2 P1
NEWCLASSMEMBER R1 R2 [public] ['describe']
GETGLOBAL R2 K9 ['print']
MOVE R3 R1
CALL R2 1 0
RETURN R0 0
)" == res2);
}

TEST_CASE("ClassInheritanceMultiLevel")
{
    ScopedFastFlag _{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = R"(
local open class A
    public x: number
end

local open class B extends A
    public y: number
end

local class C extends B
    public z: number
end

print(C)
    )";

    CHECK_EQ("\n" + compileFunction(source.c_str(), 0, 0, 0), R"(
NEWCLASS R0 no_base K3 1 [class A (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
NEWCLASS R1 R0 K6 1 [class B (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
NEWCLASS R2 R1 K9 0 [class C (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
GETGLOBAL R3 K10 ['print']
MOVE R4 R2
CALL R3 1 0
RETURN R0 0
)");
}

TEST_CASE("ExportClassInheritance")
{
    ScopedFastFlag sffs[] = {
        {FFlag::LuauExportValueSyntax, true},
        {FFlag::DebugLuauUserDefinedClasses, true},
    };

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local open class Animal
    public species: string
end

export class Cat extends Animal
    public breed: string
end
)"),
        R"(
NEWCLASS R0 no_base K3 1 [class Animal (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
NEWTABLE R2 0 0
NEWCLASS R1 R0 K6 0 [class Cat (public fields: 1, public methods: 1, private fields: 0, private methods: 0)]
SETTABLEKS R1 R2 K4 ['Cat']
GETIMPORT R3 9 [table.freeze]
MOVE R4 R2
CALL R3 1 1
RETURN R3 1
)"
    );
}

TEST_CASE("ExtendShadowedClass")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local class _ end
local _
local class l0 extends _
end
)"),
        R"(
NEWCLASS R0 no_base K2 0 [class _ (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
LOADNIL R2
NEWCLASS R1 R2 K4 0 [class l0 (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
RETURN R0 0
)"
    );
}

TEST_CASE("CyclicInheritanceDoesntWork")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local B
open class A extends B
end

open class B extends A
end
)"),
        R"(
LOADNIL R0
NEWCLASS R1 R0 K2 1 [class A (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
SETGLOBAL R1 K0 ['A']
GETGLOBAL R1 K0 ['A']
NEWCLASS R0 R1 K4 1 [class B (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
RETURN R0 0
)"
    );
}

TEST_CASE("ConstClass")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
const class Point
    public x: number
    function origin()
        return Point { x = 0 }
    end
end
local function getPoint()
    return Point
end
return Point, getPoint
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R0 U0
CONSTRUCT R1 R0 slot 0
FINCONSTRUCT R1 L0
CALL R0 1 -1
L0: RETURN R0 -1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
GETUPVAL R0 U0
RETURN R0 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K5 0 [class Point (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
DUPCLOSURE R1 K2 ['origin']
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['origin']
DUPCLOSURE R1 K6 ['getPoint']
CAPTURE VAL R0
RETURN R0 2
)");
}

TEST_CASE("GlobalClassReferencedInMethod")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
class Point
    public x: number
    function origin()
        return Point { x = 0 }
    end
end
return Point
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETGLOBAL R0 K0 ['Point']
CONSTRUCT R1 R0 slot 0
FINCONSTRUCT R1 L0
CALL R0 1 -1
L0: RETURN R0 -1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K5 0 [class Point (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
DUPCLOSURE R1 K2 ['origin']
NEWCLASSMEMBER R0 R1 [public] ['origin']
SETGLOBAL R0 K0 ['Point']
GETGLOBAL R0 K0 ['Point']
RETURN R0 1
)");
}

TEST_CASE("ClassAssignsToUpvalue")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local Point
local function define()
    class Point
    end
end
define()
return Point
)"),
        R"(
NEWCLASS R0 no_base K2 0 [class Point (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
SETUPVAL R0 U0
RETURN R0 0
)"
    );
}

TEST_CASE("ClassOverwritesLocal")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local Point = 1
class Point
end
return Point
)",
                   0,
                   2
               ),
        R"(
LOADN R0 1
NEWCLASS R0 no_base K2 0 [class Point (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
RETURN R0 1
)"
    );
}

TEST_CASE("ClassAssignsToLocalInNestedBlock")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local Point
if ... then
    class Point
    end
end
return Point
)"),
        R"(
LOADNIL R0
GETVARARGS R1 1
JUMPIFNOT R1 L0
NEWCLASS R0 no_base K2 0 [class Point (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
L0: RETURN R0 1
)"
    );
}

TEST_CASE("ClassOverwritesLocalItExtends")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    // NEWCLASS writes its target before reading the base, so the class can't be compiled directly into the base's register
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local Foo = ...
class Foo extends Foo
end
return Foo
)"),
        R"(
GETVARARGS R0 1
NEWCLASS R1 R0 K2 0 [class Foo (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
MOVE R0 R1
RETURN R0 1
)"
    );
}

TEST_CASE("ClassLocalDeclaredAfterContinueUsedInUntil")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, R"(
repeat
    if ... then continue end

    local class Foo end
until Foo
)");

        CHECK(!"Expected CompileError");
    }
    catch (Luau::CompileError& e)
    {
        CHECK_EQ(e.getLocation().begin.line + 1, 6);
        CHECK_EQ(
            std::string(e.what()), "Local Foo used in the repeat..until condition is undefined because continue statement on line 3 jumps over it"
        );
    }
}

TEST_CASE("ClassPrivateFieldClosureInUntilAfterContinue")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    // The closure's upvalue list starts with a class placeholder that the continue/until validation must skip
    Luau::BytecodeBuilder bcb;
    Luau::compileOrThrow(bcb, R"(
local class C
    private _x

    public function f(self, c)
        repeat
            if c then continue end
        until (function() return self._x end)()
    end
end
return C
)");
}

TEST_CASE("LocalClassInFunction")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
local function make(n)
    local class Counter
        public count: number
        function reset(self)
            self.count = n
        end
    end
    return Counter
end
return make
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R1 U0
SETTABLEKS R1 R0 K0 ['count']
RETURN R0 0
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R1 no_base K4 0 [class Counter (public fields: 1, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R2 P0
CAPTURE VAL R0
NEWCLASSMEMBER R1 R2 [public] ['reset']
RETURN R1 1
)");
}

TEST_CASE("LocalClassShadowedInDoBlock")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
local class Point
end
do
    local class Point
    end
    print(Point)
end
print(Point)
)"),
        R"(
NEWCLASS R0 no_base K2 0 [class Point (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
NEWCLASS R1 no_base K3 0 [class Point (public fields: 0, public methods: 1, private fields: 0, private methods: 0)]
GETIMPORT R2 5 [print]
MOVE R3 R1
CALL R2 1 0
GETIMPORT R1 5 [print]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("LocalClassInLoop")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
local classes = {}
for i = 1, 3 do
    local class Point
        function index()
            return i
        end
    end
    classes[i] = Point
end
return classes
)");

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETUPVAL R0 U0
RETURN R0 1
)");

    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWTABLE R0 0 3
LOADN R3 1
LOADN R1 3
LOADN R2 1
FORNPREP R1 L1
L0: NEWCLASS R4 no_base K3 0 [class Point (public fields: 0, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R5 P0
CAPTURE VAL R3
NEWCLASSMEMBER R4 R5 [public] ['index']
SETTABLE R4 R0 R3
FORNLOOP R1 L0
L1: RETURN R0 1
)");
}

TEST_CASE("NestedClassShadowsPrivate")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
local class Outer
    public function oMeth()
        local class Inner
            private _x
            function iMeth(self)
                return self._x
            end
        end
    end
end
)");

    // iMeth
    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETPRIVATEFIELD R1 R0 U1 0 [instance]
RETURN R1 1
)");

    // oMeth
    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R0 no_base K3 0 [class Inner (public fields: 0, public methods: 2, private fields: 1, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE UPVAL U0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['iMeth']
RETURN R0 0
)");

    // main: oMeth closure doesn't capture Outer as an upvalue despite lexically containing a private field access because the private belongs to
    // Inner
    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K3 0 [class Outer (public fields: 0, public methods: 2, private fields: 0, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['oMeth']
RETURN R0 0
)");
}

TEST_CASE("NestedClassPrivateFieldAccessOnInstanceUpvalue")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code);
    Luau::compileOrThrow(bcb, R"(
local class Outer
    private _x

    public function classMaker(inst)
        local class Inner
            private _y

            public function doStuff(self)
                return self._y + inst._x
            end
        end
        return Inner
    end
end
)");

    // Inner.doStuff: self._y resolves against Inner (U1), while inst._x resolves against Outer (U0) through the captured inst (U2)
    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
GETPRIVATEFIELD R2 R0 U1 0 [instance]
GETUPVAL R3 U2
GETPRIVATEFIELD R3 R3 U0 0 [instance]
ADD R1 R2 R3
RETURN R1 1
)");

    // Outer.classMaker: Outer is forwarded from classMaker's own upvalue, followed by Inner, then the ordinary inst upvalue
    CHECK_EQ("\n" + bcb.dumpFunction(1), R"(
NEWCLASS R1 no_base K3 0 [class Inner (public fields: 0, public methods: 2, private fields: 1, private methods: 0)]
NEWCLOSURE R2 P0
CAPTURE UPVAL U0
CAPTURE VAL R1
CAPTURE VAL R0
NEWCLASSMEMBER R1 R2 [public] ['doStuff']
RETURN R1 1
)");

    // main
    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
NEWCLASS R0 no_base K3 0 [class Outer (public fields: 0, public methods: 2, private fields: 1, private methods: 0)]
NEWCLOSURE R1 P0
CAPTURE VAL R0
NEWCLASSMEMBER R0 R1 [public] ['classMaker']
RETURN R0 0
)");
}

TEST_CASE("ClassNestingDepthLimit")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    std::string source = rep("local class C function f() ", 257) + rep("end end ", 257);

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, source);
        FAIL("Expected compile error");
    }
    catch (const Luau::CompileError& e)
    {
        CHECK_EQ(std::string(e.what()), "Class nest exceeded the maximum depth of 256");
    }
}

// A method that accesses a private field captures one upvalue per enclosing class
static std::string makeNestedPrivateAccessSource(int depth)
{
    std::string source = rep("local class C public function f(self) ", depth - 1);
    source += "local class C private _x public function f(self) return self._x end end ";
    source += rep("end end ", depth - 1);
    return source;
}

TEST_CASE("ClassNestingWithinUpvalueLimit")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    Luau::BytecodeBuilder bcb;
    Luau::compileOrThrow(bcb, makeNestedPrivateAccessSource(199));
}

TEST_CASE("ClassNestingExceedsUpvalueLimit")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    try
    {
        Luau::BytecodeBuilder bcb;
        Luau::compileOrThrow(bcb, makeNestedPrivateAccessSource(200));
        FAIL("Expected compile error");
    }
    catch (const Luau::CompileError& e)
    {
        CHECK(std::string(e.what()).find("exceeded limit 200") != std::string::npos);
    }
}

TEST_CASE("ClassConstruction")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0Constants(R"(
local x, y = ...
local class Point
    public x
    public y
end

local a = Point{x = 1}
local b = Point{x = 2, y = 3}
local c = Point{x = 3, y = x}
local d = Point{x = x * y, y = x - y}
return a, b, c, d
)"),
        R"(
K0: 'Point'
K1: 'x'
K2: 'y'
K3: '__init'
K4: class Point (public fields: 2, public methods: 1, private fields: 0, private methods: 0)
  props:
    K1 ['x']
    K2 ['y']
  methods:
    K3 ['__init']
K5: 1
K6: {['x'] = 1 #0} sizenode=1
K7: 2
K8: 3
K9: {['x'] = 2 #1, ['y'] = 3 #0} sizenode=2
K10: {['x'] = 3 #1, ['y'] #0} sizenode=2
K11: {['x'] #1, ['y'] #0} sizenode=2
slot 0: shape K6
slot 1: shape K9
slot 2: shape K10
slot 3: shape K11
GETVARARGS R0 2
NEWCLASS R2 no_base K4 0 [class Point (public fields: 2, public methods: 1, private fields: 0, private methods: 0)]
MOVE R3 R2
CONSTRUCT R4 R3 slot 0
FINCONSTRUCT R4 L0
CALL R3 1 1
L0: MOVE R4 R2
CONSTRUCT R5 R4 slot 1
FINCONSTRUCT R5 L1
CALL R4 1 1
L1: MOVE R5 R2
CONSTRUCT R6 R5 slot 2
SETTABLEKS R0 R6 K2 ['y']
FINCONSTRUCT R6 L2
CALL R5 1 1
L2: MOVE R6 R2
CONSTRUCT R7 R6 slot 3
MUL R8 R0 R1
SETTABLEKS R8 R7 K1 ['x']
SUB R8 R0 R1
SETTABLEKS R8 R7 K2 ['y']
FINCONSTRUCT R7 L3
CALL R6 1 1
L3: RETURN R3 4
)"
    );
}

TEST_CASE("NoFastcallConstruction")
{
    ScopedFastFlag sff{FFlag::DebugLuauUserDefinedClasses, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
pcall{}
)"),
        R"(
NEWTABLE R1 0 0
FASTPCALL pcall L0
GETIMPORT R0 1 [pcall]
CALL R0 1 0
L0: RETURN R0 0
)"
    );
}

TEST_CASE("ProtectedCalls")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, b = ...
local s, value = pcall(rawequal, a, b)
return s, value
)"),
        R"(
GETVARARGS R0 2
GETIMPORT R3 1 [rawequal]
MOVE R4 R0
MOVE R5 R1
FASTPCALL pcall L0
GETIMPORT R2 3 [pcall]
CALL R2 3 2
L0: RETURN R2 2
)"
    );

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a, b = ...
local s, value = xpcall(rawequal, function(err) return err .. '!' end, a, b)
return s, value
)",
                   1
               ),
        R"(
GETVARARGS R0 2
GETIMPORT R3 1 [rawequal]
DUPCLOSURE R4 K2 []
MOVE R5 R0
MOVE R6 R1
FASTPCALL xpcall L0
GETIMPORT R2 4 [xpcall]
CALL R2 4 2
L0: RETURN R2 2
)"
    );
}

TEST_CASE("IfLocal")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                print(x)
            end
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
L0: RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalElse")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                print(x)
            else
                print("nil")
            end
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
L0: GETIMPORT R0 3 [print]
LOADK R1 K4 ['nil']
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalElseif")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                print(x)
            elseif local x = getValue2() then
                print(-x)
            else
                print("nil")
            end
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
RETURN R0 0
L0: GETIMPORT R0 5 [getValue2]
CALL R0 0 1
JUMPIFNOT R0 L1
GETIMPORT R1 3 [print]
MINUS R2 R0
CALL R1 1 0
RETURN R0 0
L1: GETIMPORT R0 3 [print]
LOADK R1 K6 ['nil']
CALL R0 1 0
RETURN R0 0
)"
    );
}
TEST_CASE("IfLocalNoElseTrailingCode")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                print(x)
            end
            print("after")
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
L0: GETIMPORT R0 3 [print]
LOADK R1 K4 ['after']
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalElseTrailingCode")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                print(x)
            else
                print("nil")
            end
            print("after")
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
JUMP L1
L0: GETIMPORT R0 3 [print]
LOADK R1 K4 ['nil']
CALL R0 1 0
L1: GETIMPORT R0 3 [print]
LOADK R1 K5 ['after']
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalThenReturns")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                return x
            else
                print("nil")
            end
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
RETURN R0 1
L0: GETIMPORT R0 3 [print]
LOADK R1 K4 ['nil']
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalNested")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if local x = getValue() then
                if local y = getOther() then
                    print(x, y)
                end
                print(x)
            end
            print("after")
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L1
GETIMPORT R1 3 [getOther]
CALL R1 0 1
JUMPIFNOT R1 L0
GETIMPORT R2 5 [print]
MOVE R3 R0
MOVE R4 R1
CALL R2 2 0
L0: GETIMPORT R1 5 [print]
MOVE R2 R0
CALL R1 1 0
L1: GETIMPORT R0 5 [print]
LOADK R1 K6 ['after']
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalConstantPropagation")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            local y = 10

            if local x = 123 then
                print(x * y)
            else
                print(5)
            end
        )"),
        R"(
LOADN R0 123
GETIMPORT R1 1 [print]
LOADN R2 1230
CALL R1 1 0
RETURN R0 0
)"
    );

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            local y = 10

            if local x = false then
                print(if x then 12 else y)
            else
                print(5)
            end
        )"),
        R"(
GETIMPORT R0 1 [print]
LOADN R1 5
CALL R0 1 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalTypePropagation")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    const char* source = R"(
function foo(a: number)
    if local b = a then
        return b + b
    end
    return 0
end
)";
    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Types);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.typeInfoLevel = 1;
    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
R0: number [argument]
R1: number from 0 to 4
MOVE R1 R0
JUMPIFNOT R1 L0
ADD R2 R1 R1
RETURN R2 1
L0: LOADN R1 0
RETURN R1 1
)");
}

TEST_CASE("IfLocalEarlyTerminateNoClose")
{
    ScopedFastFlag sffs[] = {{FFlag::LuauExperimentalIfLocalSyntax, true}};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
            local f
            for i = 1, 10 do
                if local x = foo() then
                    f = function() x *= 2 end
                    break
                end
            end
            f()
        )",
                   1
               ),
        R"(
LOADNIL R0
LOADN R3 1
LOADN R1 10
LOADN R2 1
FORNPREP R1 L2
L0: GETIMPORT R4 1 [foo]
CALL R4 0 1
JUMPIFNOT R4 L1
NEWCLOSURE R0 P0
CAPTURE REF R4
CLOSEUPVALS R4
JUMP L2
L1: FORNLOOP R1 L0
L2: MOVE R1 R0
CALL R1 0 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfConst")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            if const x = getValue() then
                print(x)
            end
        )"),
        R"(
GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L0
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
L0: RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalUpvalueCapture")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
            local captured
            if local x = getValue() then
                captured = function() return x end
            end
            return captured
        )",
                   1
               ),
        R"(
LOADNIL R0
GETIMPORT R1 1 [getValue]
CALL R1 0 1
JUMPIFNOT R1 L0
DUPCLOSURE R0 K2 []
CAPTURE VAL R1
L0: RETURN R0 1
)"
    );
}

TEST_CASE("IfLocalMultipleReturnTruncated")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
            local function multi() return 1, 2, 3 end
            if local x = multi() then
                print(x)
            end
        )",
                   1
               ),
        R"(
DUPCLOSURE R0 K0 ['multi']
MOVE R1 R0
CALL R1 0 1
JUMPIFNOT R1 L0
GETIMPORT R2 2 [print]
MOVE R3 R1
CALL R2 1 0
L0: RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalExpression")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            local r = if local x = getValue() then x else 0
        )"),
        R"(
GETIMPORT R1 1 [getValue]
CALL R1 0 1
JUMPIFNOT R1 L0
MOVE R0 R1
RETURN R0 0
L0: LOADN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfConstExpression")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            local r = if const x = getValue() then x else 0
        )"),
        R"(
GETIMPORT R1 1 [getValue]
CALL R1 0 1
JUMPIFNOT R1 L0
MOVE R0 R1
RETURN R0 0
L0: LOADN R0 0
RETURN R0 0
)"
    );
}

TEST_CASE("IfLocalExpressionReturn")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            return if local x = getValue() then x else 0
        )"),
        R"(
GETIMPORT R1 1 [getValue]
CALL R1 0 1
JUMPIFNOT R1 L0
MOVE R0 R1
RETURN R0 1
L0: LOADN R0 0
RETURN R0 1
)"
    );
}

TEST_CASE("IfLocalExpressionUpvalueCapture")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalIfLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
            local capture = if local x = getValue() then function() return x end else nil
            return capture
        )",
                   1
               ),
        R"(
GETIMPORT R1 1 [getValue]
CALL R1 0 1
JUMPIFNOT R1 L0
DUPCLOSURE R0 K2 []
CAPTURE VAL R1
RETURN R0 1
L0: LOADNIL R0
RETURN R0 1
)"
    );
}

TEST_CASE("WhileLocal")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalWhileLocalSyntax, true};

    CHECK_EQ(
        "\n" + compileFunction0(R"(
            while local x = getValue() do
                print(x)
            end
        )"),
        R"(
L0: GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L1
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
JUMPBACK L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("WhileLocalConstantFalse")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalWhileLocalSyntax, true};

    // A constant-false condition means the body never runs, so nothing is emitted for the loop.
    CHECK_EQ(
        "\n" + compileFunction0(R"(
            while local x = false do
                print(x)
            end
        )"),
        R"(
RETURN R0 0
)"
    );
}

TEST_CASE("WhileConst")
{
    ScopedFastFlag sff{FFlag::LuauExperimentalWhileLocalSyntax, true};

    // `while const` should be identical to `while local`
    CHECK_EQ(
        "\n" + compileFunction0(R"(
            while const x = getValue() do
                print(x)
            end
        )"),
        R"(
L0: GETIMPORT R0 1 [getValue]
CALL R0 0 1
JUMPIFNOT R0 L1
GETIMPORT R1 3 [print]
MOVE R2 R0
CALL R1 1 0
JUMPBACK L0
L1: RETURN R0 0
)"
    );
}

TEST_CASE("LocalRegisterReuse")
{
    const char* source = R"(
local a, b, c = ...

a += 1
b += 2
c += 3

local h = a * b
local l = c / a
local n = h / l

return n + 1
        )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0 (b): reg 1, start pc 2 line 4, end pc 5 line 8
local 1 (c): reg 2, start pc 2 line 4, end pc 6 line 9
local 2 (a): reg 0, start pc 2 line 4, end pc 9 line 12
local 3 (l): reg 1, start pc 7 line 10, end pc 9 line 12
local 4 (h): reg 3, start pc 6 line 9, end pc 9 line 12
local 5 (n): reg 2, start pc 8 line 12, end pc 9 line 12
2: GETVARARGS R0 3
4: ADDK R0 R0 K0 [1]
5: ADDK R1 R1 K1 [2]
6: ADDK R2 R2 K2 [3]
8: MUL R3 R0 R1
9: DIV R1 R2 R0
10: DIV R2 R3 R1
12: ADDK R4 R2 K0 [1]
12: RETURN R4 1
)");
}

TEST_CASE("LocalRegisterReuseFunction")
{
    const char* source = R"(
local a, b, c = ...

local function helper(x, y)
    return x * y
end

local h = helper(a, b)

local function utility(x, y)
    return x / y
end

local l = utility(c, a)

local n = h / l

return n + 1
        )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(2), R"(
local 0 (helper): reg 3, start pc 3 line 8, end pc 6 line 8
local 1 (b): reg 1, start pc 2 line 4, end pc 7 line 10
local 2 (utility): reg 3, start pc 8 line 14, end pc 12 line 14
local 3 (a): reg 0, start pc 2 line 4, end pc 15 line 18
local 4 (l): reg 1, start pc 13 line 16, end pc 15 line 18
local 5 (c): reg 2, start pc 2 line 4, end pc 15 line 18
local 6 (h): reg 4, start pc 7 line 10, end pc 15 line 18
local 7 (n): reg 3, start pc 14 line 18, end pc 15 line 18
2: GETVARARGS R0 3
4: DUPCLOSURE R3 K0 ['helper']
8: MOVE R4 R3
8: MOVE R5 R0
8: MOVE R6 R1
8: CALL R4 2 1
10: DUPCLOSURE R3 K1 ['utility']
14: MOVE R5 R3
14: MOVE R6 R2
14: MOVE R7 R0
14: CALL R5 2 1
14: MOVE R1 R5
16: DIV R3 R4 R1
18: ADDK R5 R3 K2 [1]
18: RETURN R5 1
)");
}

TEST_CASE("LocalRegisterReuseUnused")
{
    const char* source = R"(
local a = ...

local x = a + 1
local y = a * 2
local z = a / 5

return a
        )";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0 (x): reg 1, start pc 3 line 5, no live range
local 1 (y): reg 1, start pc 4 line 6, no live range
local 2 (a): reg 0, start pc 2 line 4, end pc 5 line 8
local 3 (z): reg 1, start pc 5 line 8, end pc 5 line 8
2: GETVARARGS R0 1
4: ADDK R1 R0 K0 [1]
5: MULK R1 R0 K1 [2]
6: DIVK R1 R0 K2 [5]
8: RETURN R0 1
)");
}

TEST_CASE("LocalRegisterReuseAliasedLocalsDoesNotDuplicateRegisters")
{
    const char* source = R"(
local a, x, y = ...
local b = a
local _ = b
local c = x + 0
local d = y + 0
local keep = x
return c - d
)";

    Luau::BytecodeBuilder bcb;
    bcb.setDumpFlags(Luau::BytecodeBuilder::Dump_Code | Luau::BytecodeBuilder::Dump_Lines | Luau::BytecodeBuilder::Dump_Locals);
    bcb.setDumpSource(source);

    Luau::CompileOptions options;
    options.debugLevel = 2;

    Luau::compileOrThrow(bcb, source, options);

    CHECK_EQ("\n" + bcb.dumpFunction(0), R"(
local 0 (a): reg 0, start pc 2 line 5, no live range
local 1 (b): reg 0, start pc 2 line 5, no live range
local 2 (_): reg 0, start pc 2 line 5, no live range
local 3 (x): reg 1, start pc 2 line 5, end pc 3 line 6
local 4 (y): reg 2, start pc 2 line 5, end pc 5 line 8
local 5 (c): reg 0, start pc 3 line 6, end pc 5 line 8
local 6 (d): reg 3, start pc 4 line 8, end pc 5 line 8
local 7 (keep): reg 1, start pc 4 line 8, end pc 5 line 8
2: GETVARARGS R0 3
5: ADDK R0 R1 K0 [0]
6: ADDK R3 R2 K0 [0]
8: SUB R4 R0 R3
8: RETURN R4 1
)");
}

TEST_CASE("LocalRegisterReuseUnrolledLocals")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local a, x = ...
for i = 1, 2 do
    local b = a
    local _ = b
    local c = x + 0
end
)",
                   0,
                   2
               ),
        R"(
GETVARARGS R0 2
ADDK R2 R1 K0 [0]
ADDK R2 R1 K0 [0]
RETURN R0 0
)"
    );
}

TEST_CASE("LocalRegisterReuseGroup")
{
    CHECK_EQ(
        "\n" + compileFunction0(R"(
local a, x = ...
local b = a
local c = x + 0
return b - c
)"),
        R"(
GETVARARGS R0 2
ADDK R2 R1 K0 [0]
SUB R3 R0 R2
RETURN R3 1
)"
    );
}

TEST_CASE("LocalRegisterReuseInlinedLocals")
{
    CHECK_EQ(
        "\n" + compileFunction(
                   R"(
local function inner(a)
    local x = a + 1
    local y = a * 2
    return y + 1
end

local function outer(a)
    return inner(a)
end
)",
                   1,
                   2
               ),
        R"(
ADDK R2 R0 K0 [1]
MULK R2 R0 K1 [2]
ADDK R1 R2 K0 [1]
RETURN R1 1
)"
    );
}

TEST_SUITE_END();
