// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/BytecodeBuilder.h"
#include "Luau/BytecodeDump.h"
#include "Luau/BytecodeGraph.h"
#include "Luau/BytecodeSlotAllocation.h"
#include "Luau/BytecodeWire.h"
#include "Luau/BytecodeValidation.h"
#include "Luau/BytecodeCallInliner.h"
#include "Luau/Compiler.h"
#include "Luau/Parser.h"
#include "Luau/Sccp.h"

#include <optional>
#include <unordered_set>

#include "Fixture.h"

#include "doctest.h"

using namespace Luau;
using namespace Luau::Bytecode;

LUAU_FASTFLAG(LuauInlinerNamecallSelfFromMove)

namespace
{

struct BytecodeRes
{
    std::string inlineeBytecode;
    std::string callerBytecode;
    std::vector<std::string> stringTable;
};

struct BytecodeInlinerFixture
{
    std::string printFunction(CompTimeBcFunction& function)
    {
        BytecodeBuilder bcb;
        bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
        std::string result = toFunctionBytecode(bcb, function);
        REQUIRE(!result.empty());
        return bcb.dumpFunction(0);
    }

    SlotAllocationResult allocateSlots(CompTimeBcFunction& function)
    {
        // runtime inliner graphs do not contain compiler-local metadata
        function.locals.clear();
        function.localTypes.clear();
        REQUIRE(verifyUseConsistency(function));
        SlotAllocationResult result = allocateBytecodeSlots(function);
        REQUIRE(verifyUseConsistency(function));
        return result;
    }

    size_t countOpcode(const CompTimeBcFunction& function, LuauOpcode opcode)
    {
        size_t result = 0;
        for (const BcBlock& block : function.blocks)
        {
            if (block.flags & BcBlockFlag::Dead)
                continue;
            for (BcOp instruction : block.ops)
                result += static_cast<size_t>(function.instructions[instruction.index].op == opcode);
        }
        return result;
    }

    std::optional<std::pair<Bytecode::CompTimeBcFunction, Bytecode::CompTimeBcFunction>> compileAndInline(
        std::string_view src,
        uint32_t callIdx = 0,
        int optimizationLevel = 0
    )
    {
        auto res = buildBytecode(src, optimizationLevel);

        REQUIRE(res);

        auto& [inlinee, caller] = *res;
        BcOp call;
        uint32_t idx = 0;
        for (uint32_t i = 0; i < caller.instructions.size(); i++)
            if (caller.instructions[i].op == LOP_CALLFB && idx++ == callIdx)
            {
                call = BcOp{BcOpKind::Inst, i};
                break;
            }
        LUAU_ASSERT(call.kind != BcOpKind::None);
        if (!inlineCall(caller, inlinee, call, 0))
            return {};
        return res;
    }

    std::string inlineAndPrint(std::string_view src, uint32_t callIdx = 0, bool foldConstants = false, int optimizationLevel = 0)
    {
        auto res = compileAndInline(src, callIdx, optimizationLevel);

        REQUIRE(res);
        REQUIRE_EQ(verifyUseConsistency(res->second), true);

        if (foldConstants)
        {
            BcVmConstImpl impl(res->second);
            Bytecode::foldConstants(res->second, impl);
        }
        REQUIRE(verifyUseConsistency(res->second));

        return printFunction(res->second);
    }

    std::optional<std::pair<Bytecode::CompTimeBcFunction, Bytecode::CompTimeBcFunction>> buildBytecode(
        std::string_view src,
        int optimizationLevel = 0
    )
    {
        auto bytecode = getFunctionBytecode(src, optimizationLevel);
        if (bytecode)
        {
            strings = bytecode->stringTable;
            std::vector<std::string_view> table;
            for (std::string& s : strings)
                table.push_back(s);
            std::optional<CompTimeBcFunction> inlinee = Bytecode::fromFunctionBytecode(bytecode->inlineeBytecode, table);
            LUAU_ASSERT(inlinee && inlinee->debugname == "inlinee");
            std::optional<CompTimeBcFunction> caller = Bytecode::fromFunctionBytecode(bytecode->callerBytecode, table);
            LUAU_ASSERT(caller && caller->debugname == "caller");
            return {{*inlinee, *caller}};
        }
        return {};
    }

    std::vector<CompTimeBcFunction> buildGraphs(std::string_view src, int optimizationLevel = 1)
    {
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = Parser::parse(src.data(), src.size(), names, allocator, ParseOptions{});
        REQUIRE(result.errors.empty());

        BytecodeBuilder bcb;
        bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
        CompileOptions opts;
        opts.optimizationLevel = optimizationLevel;
        compileOrThrow(bcb, result, names, opts);

        strings = extractStringTable(bcb);
        std::vector<std::string_view> table;
        table.reserve(strings.size());
        for (std::string& s : strings)
            table.push_back(s);

        std::vector<CompTimeBcFunction> graphs;
        for (uint32_t fi = 0; fi < bcb.getFunctionCount(); fi++)
        {
            std::optional<CompTimeBcFunction> fn = Bytecode::fromFunctionBytecode(bcb.getFunctionData(fi), table);
            REQUIRE(fn);
            graphs.push_back(std::move(*fn));
        }
        return graphs;
    }

    std::optional<BytecodeRes> getFunctionBytecode(std::string_view src, int optimizationLevel = 0)
    {
        Allocator allocator;
        AstNameTable names(allocator);
        ParseResult result = Parser::parse(src.data(), src.size(), names, allocator, ParseOptions{});
        if (!result.errors.empty())
        {
            std::string message;

            for (const auto& error : result.errors)
            {
                if (!message.empty())
                    message += "\n";

                message += error.what();
            }

            printf("Parse error: %s\n", message.c_str());
        }
        BytecodeBuilder bcb;
        bcb.setDumpFlags(BytecodeBuilder::Dump_Code);
        try
        {
            CompileOptions opts;
            opts.optimizationLevel = optimizationLevel;
            compileOrThrow(bcb, result, names, opts);
            uint32_t funcCount = bcb.getFunctionCount();
            LUAU_ASSERT(funcCount >= 3);
            return {{bcb.getFunctionData(funcCount - 3), bcb.getFunctionData(funcCount - 2), extractStringTable(bcb)}};
        }
        catch (CompileError& e)
        {
            std::string error = format(":%d: %s", e.getLocation().begin.line + 1, e.what());
            BytecodeBuilder::getError(error);
            printf("Compilation error: %s\n", error.c_str());
        }
        return {};
    }

    std::vector<std::string> extractStringTable(BytecodeBuilder& bcb)
    {
        std::string bytecode = bcb.getBytecode();
        const char* data = bytecode.data();
        size_t offset = 2; // skip versions
        std::vector<std::string> result;
        uint32_t stringsCount = readVarInt(data, offset);
        for (uint32_t i = 0; i < stringsCount; i++)
        {
            uint32_t strLen = readVarInt(data, offset);
            std::string str;
            str.assign(data + offset, strLen);
            offset += strLen;
            result.push_back(str);
        }
        return result;
    }

    std::optional<std::pair<BcOp, BcOp>> findDanglingPhiOperand(const CompTimeBcFunction& fn)
    {
        std::unordered_set<BcOp, BcOpHash> livePhis;
        for (const BcBlock& block : fn.blocks)
        {
            if (block.flags & BcBlockFlag::Dead)
                continue;
            for (const BcOp& phiOp : block.phis)
                livePhis.insert(phiOp);
        }

        auto dangles = [&](BcOp operand)
        {
            return operand.kind == BcOpKind::Phi && livePhis.count(operand) == 0;
        };

        for (const BcBlock& block : fn.blocks)
        {
            if (block.flags & BcBlockFlag::Dead)
                continue;
            for (const BcOp& phiOp : block.phis)
            {
                for (BcOp operand : fn.phis[phiOp.index].ops)
                {
                    if (dangles(operand))
                        return std::make_pair(phiOp, operand);
                }
            }
            for (const BcOp& instOp : block.ops)
            {
                for (BcOp operand : fn.instructions[instOp.index].ops)
                {
                    if (dangles(operand))
                        return std::make_pair(instOp, operand);
                }
            }
        }
        return std::nullopt;
    }

    std::vector<std::string> strings;
};

} // namespace

TEST_SUITE_BEGIN("BytecodeInliner");

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "simple_inlining")
{

    /*
        Function 0 (inlinee):
        ADD R2 R0 R1
        RETURN R2 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        LOADK R3 K0 [42]
        CALLFB R1 2 1 [0]
        LOADK R3 K1 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */
    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, b)
            return a + b
        end
    
        local function caller(x)
            local result = inlinee(x, 42)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [42]
CMPPROTO R1 #0 L0
ADD R4 R2 R3
MOVE R1 R4
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "simple_inlining_undercall")
{

    /*
        Function 0 (inlinee):
        MOVE R3 R1
        JUMPIF R3 L0
        LOADK R3 K0 [42]
        L0: ADD R2 R0 R3
        RETURN R2 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        CALL R1 1 1
        LOADK R3 K0 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */
    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, b)
            return a + (b or 42)
        end
    
        local function caller(x)
            local result = inlinee(x)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
CMPPROTO R1 #0 L1
LOADNIL R3
MOVE R5 R3
JUMPIF R5 L0
LOADK R5 K1 [42]
L0: ADD R4 R2 R5
MOVE R1 R4
JUMP L2
L1: CALLFB R1 1 1 [-1]
L2: LOADK R3 K0 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "simple_inlining_under_return")
{

    /*
        Function 0 (inlinee):
        RETURN R0 1

        Function 1 (caller):
        GETUPVAL R0 U0
        LOADK R1 K0 [10]
        CALL R0 1 2
        RETURN R1 1
    */
    // NB: there are 2 RETURNs because BytecodeBuilder replaces JUMP to RETURN with RETURN
    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a)
            return a
        end

        local function caller()
            local r1, r2 = inlinee(10)
            return r2
        end
    )"),
        R"(
GETUPVAL R0 U0
LOADK R1 K0 [10]
CMPPROTO R0 #0 L0
MOVE R0 R1
LOADNIL R1
RETURN R1 1
L0: CALLFB R0 1 2 [-1]
RETURN R1 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "namecall_inlining")
{
    ScopedFastFlag namecallSelfFromMove{FFlag::LuauInlinerNamecallSelfFromMove, true};

    /*
        Function 0 (inlinee):
        GETTABLEKS R3 R0 K0 ['v']
        ADD R2 R3 R1
        RETURN R2 1

        Function 1 (caller):
        DUPTABLE R1 2
        LOADK R2 K0 ['v']
        LOADK R3 K3 [7]
        SETTABLE R3 R1 R2
        LOADK R2 K1 ['inlinee']
        GETUPVAL R3 U0
        SETTABLE R3 R1 R2
        LOADK R4 K4 [42]
        NAMECALL R2 R1 K1 ['inlinee']
        CALLFB R2 2 1 [0]
        LOADK R4 K5 [2]
        ADD R3 R2 R4
        RETURN R3 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(t, x)
            return t.v + x
        end
    
        local function caller(x)
            local t = {v = 7, inlinee = inlinee}
            local result = t:inlinee(42)
            return result + 2
        end
    )"),
        R"(
DUPTABLE R1 2
LOADK R2 K0 ['v']
LOADK R3 K3 [7]
SETTABLE R3 R1 R2
LOADK R2 K1 ['inlinee']
GETUPVAL R3 U0
SETTABLE R3 R1 R2
LOADK R4 K4 [42]
MOVE R3 R1
GETTABLEKS R2 R3 K1 ['inlinee']
CMPPROTO R2 #0 L0
GETTABLEKS R6 R3 K0 ['v']
ADD R5 R6 R4
MOVE R2 R5
JUMP L1
L0: NAMECALL R2 R3 K1 ['inlinee']
CALLFB R2 2 1 [-1]
L1: LOADK R4 K5 [2]
ADD R3 R2 R4
RETURN R3 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "early_return_inlining")
{

    /*
        Function 0 (inlinee):
        LOADK R2 K0 [0]
        JUMPIFNOTLT R1 R2 L0
        SUB R2 R0 R1
        RETURN R2 1
        L0: ADD R2 R0 R1
        RETURN R2 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        LOADK R3 K0 [42]
        CALL R1 2 1
        LOADK R3 K1 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, b)
            if b < 0 then return a - b end
            return a + b
        end
    
        local function caller(x)
            local result = inlinee(x, 42)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [42]
CMPPROTO R1 #0 L1
LOADK R4 K2 [0]
JUMPIFNOTLT R3 R4 L0
SUB R4 R2 R3
MOVE R1 R4
JUMP L2
L0: ADD R4 R2 R3
MOVE R1 R4
JUMP L2
L1: CALLFB R1 2 1 [-1]
L2: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "multi_return_inlining")
{

    /*
        Function 0 (inlinee):
        LOADK R2 K0 [0]
        JUMPIFNOTLT R1 R2 L0
        SUB R2 R0 R1
        RETURN R2 1
        L0: ADD R2 R0 R1
        LOADK R3 K2 [12]
        RETURN R2 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        LOADK R3 K0 [42]
        CALLFB R1 2 1 [0]
        LOADK R3 K1 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, b)
            if b < 0 then return a - b end
            return a + b, 12
        end
    
        local function caller(x)
            local result = inlinee(x, 42)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [42]
CMPPROTO R1 #0 L1
LOADK R4 K2 [0]
JUMPIFNOTLT R3 R4 L0
SUB R4 R2 R3
MOVE R1 R4
JUMP L2
L0: ADD R4 R2 R3
LOADK R5 K3 [12]
MOVE R1 R4
MOVE R2 R5
JUMP L2
L1: CALLFB R1 2 1 [-1]
L2: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "var_return_inlining")
{

    // If target contains vararg returns it cannot be inlined.
    REQUIRE(!compileAndInline(R"(
        local function inlinee(a, b)
            return g(a, b)
        end

        local function caller(x)
            local a, b = inlinee(x, 42)
            return a + b
        end
    )"));
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "vararg_func_inlining")
{

    /*
        Function 0 (inlinee):
        LOADK R0 K0 [12]
        GETVARARGS R1 2
        LOADK R3 K1 [0]
        JUMPIFNOTLT R2 R3 L0
        SUB R3 R1 R2
        RETURN R3 1
        L0: ADD R3 R1 R2
        RETURN R3 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        LOADK R3 K0 [42]
        CALL R1 2 1
        LOADK R3 K1 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(...)
            local x = 12
            local a, b = ...
            if b < 0 then return a - b end
            return a + b
        end

        local function caller(x)
            local result = inlinee(x, 42)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [42]
CMPPROTO R1 #0 L1
LOADK R4 K2 [12]
MOVE R5 R2
MOVE R6 R3
LOADK R7 K3 [0]
JUMPIFNOTLT R6 R7 L0
SUB R7 R5 R6
MOVE R1 R7
JUMP L2
L0: ADD R7 R5 R6
MOVE R1 R7
JUMP L2
L1: CALLFB R1 2 1 [-1]
L2: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "mixed_vararg_func_inlining")
{

    /*
        Function 0 (inlinee):
        GETVARARGS R1 1
        ADD R2 R0 R1
        RETURN R2 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        LOADK R3 K0 [100]
        CALL R1 2 1
        LOADK R3 K1 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, ...)
            local b = ...
            return a + b
        end
        local function caller(x)
            local result = inlinee(x, 100)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [100]
CMPPROTO R1 #0 L0
MOVE R4 R2
MOVE R5 R3
ADD R6 R4 R5
MOVE R1 R6
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}


TEST_CASE_FIXTURE(BytecodeInlinerFixture, "mixed_vararg_func_inlining_nil_factory")
{

    /*
        Function 0 (inlinee):
        GETVARARGS R2 2
        ADD R6 R0 R1
        ADD R5 R6 R2
        ADD R4 R5 R3
        RETURN R4 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        LOADK R3 K0 [100]
        CALL R1 2 1
        LOADK R3 K1 [2]
        ADD R2 R1 R3
        RETURN R2 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, b, ...)
            local c, d = ...
            return a + b + c + d
        end
        local function caller(x)
            local result = inlinee(x, 100)
            return result + 2
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [100]
CMPPROTO R1 #0 L0
MOVE R4 R2
MOVE R5 R3
LOADNIL R6
LOADNIL R7
ADD R10 R4 R5
ADD R9 R10 R6
ADD R8 R9 R7
MOVE R1 R8
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "vararg_func_vararg_multi_usage")
{

    /*
        Function 0 (inlinee):
        NEWTABLE R0 0 2
        LOADK R1 K0 [1]
        LOADK R2 K1 [2]
        GETVARARGS R3 -1
        SETLIST R0 R1 -1 [1]
        LOADK R2 K2 [3]
        GETTABLE R1 R0 R2
        RETURN R1 1

        Function 1 (caller):
        GETUPVAL R0 U0
        LOADK R1 K0 [10]
        LOADK R2 K1 [20]
        LOADK R3 K2 [30]
        CALL R0 3 1
        RETURN R0 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(...)
            local t = {1, 2, ...}
            return t[3]
        end

        local function caller()
            local result = inlinee(10, 20, 30)
            return result
        end
    )"),
        R"(
GETUPVAL R0 U0
LOADK R1 K0 [10]
LOADK R2 K1 [20]
LOADK R3 K2 [30]
CMPPROTO R0 #0 L0
NEWTABLE R4 0 2
LOADK R5 K3 [1]
LOADK R6 K4 [2]
MOVE R7 R1
MOVE R8 R2
MOVE R9 R3
SETLIST R4 R5 5 [1]
LOADK R6 K5 [3]
GETTABLE R5 R4 R6
MOVE R0 R5
RETURN R0 1
L0: CALLFB R0 3 1 [-1]
RETURN R0 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "vararg_func_vararg_multi_usage_2")
{

    /*
        Function 0 (inlinee):
        NEWTABLE R1 0 2
        LOADK R2 K0 [1]
        MOVE R3 R0
        GETVARARGS R4 -1
        SETLIST R1 R2 -1 [1]
        LOADK R3 K1 [3]
        GETTABLE R2 R1 R3
        RETURN R2 1

        Function 1 (caller):
        GETUPVAL R0 U0
        LOADK R1 K0 [10]
        LOADK R2 K1 [20]
        LOADK R3 K2 [30]
        CALL R0 3 1
        RETURN R0 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, ...)
            local t = {1, a, ...}
            return t[3]
        end

        local function caller()
            local result = inlinee(10, 20, 30)
            return result
        end
    )"),
        R"(
GETUPVAL R0 U0
LOADK R1 K0 [10]
LOADK R2 K1 [20]
LOADK R3 K2 [30]
CMPPROTO R0 #0 L0
MOVE R4 R1
NEWTABLE R5 0 2
LOADK R6 K3 [1]
MOVE R7 R4
MOVE R8 R2
MOVE R9 R3
SETLIST R5 R6 4 [1]
LOADK R7 K4 [3]
GETTABLE R6 R5 R7
MOVE R0 R6
RETURN R0 1
L0: CALLFB R0 3 1 [-1]
RETURN R0 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "loop_phis")
{

    /*
        Function 0 (inlinee):
        LOADK R1 K0 [0]
        LOADK R4 K1 [1]
        MOVE R2 R0
        LOADN R3 1
        FORNPREP R2 L3
        L0: LOADK R7 K1 [1]
        MOVE R5 R4
        LOADN R6 1
        FORNPREP R5 L2
        L1: ADD R1 R1 R7
        FORNLOOP R5 L1
        L2: FORNLOOP R2 L0
        L3: RETURN R1 1

        Function 1 (caller):
        GETUPVAL R1 U0
        MOVE R2 R0
        CALL R1 1 1
        RETURN R1 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(n)
            local sum = 0
            for i = 1, n do
                for j = 1, i do
                    sum = sum + j
                end
            end
            return sum
        end

        local function caller(x)
            local r = inlinee(x)
            return r
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
CMPPROTO R1 #0 L4
LOADK R3 K0 [0]
LOADK R6 K1 [1]
MOVE R4 R2
LOADN R5 1
FORNPREP R4 L3
L0: LOADK R9 K1 [1]
MOVE R7 R6
LOADN R8 1
FORNPREP R7 L2
L1: ADD R3 R3 R9
FORNLOOP R7 L1
L2: FORNLOOP R4 L0
L3: MOVE R1 R3
RETURN R1 1
L4: CALLFB R1 1 1 [-1]
RETURN R1 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "preserve_loop_phi_registers_when_inlining")
{

    auto res = compileAndInline(R"(
        local function inlinee(t)
            local sum = 0
            for _, row in t do
                for _, value in row do
                    sum = sum + value
                end
            end
            return sum
        end

        local function caller(x)
            local result = inlinee(x)
            return result
        end
    )");

    REQUIRE(res);

    // for-loop state is represented by loop-carried phis, check that we have them and that they have registers associated
    size_t inlineeRegisteredPhiCount = 0;
    for (const auto& entry : res->first.regs)
        if (entry.first.kind == BcOpKind::Phi)
            ++inlineeRegisteredPhiCount;

    REQUIRE(inlineeRegisteredPhiCount > 0);

    // the caller has no loop or control-flow join so a phi here can only have come from call inlining the loop phis
    // need to ensure that we did not lose this register assignment here
    size_t callerRegisteredPhiCount = 0;
    for (const auto& entry : res->second.regs)
        if (entry.first.kind == BcOpKind::Phi)
            ++callerRegisteredPhiCount;

    CHECK_GT(callerRegisteredPhiCount, 0);
    CHECK(verifyUseConsistency(res->second));

    BytecodeBuilder bcb;
    std::string result = toFunctionBytecode(bcb, res->second);
    REQUIRE(!result.empty());
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "retain_target_on_block_split")
{

    /*
        Function 0 (inlinee):
        LOADK R2 K0 [1]
        ADD R1 R0 R2
        RETURN R1 1

        Function 1 (caller):
        LOADK R1 K0 [0]
        LOADK R4 K1 [1]
        MOVE R2 R0
        LOADN R3 1
        FORNPREP R2 L1
        L0: GETUPVAL R5 U0
        MOVE R6 R4
        CALL R5 1 1
        ADD R1 R1 R5
        FORNLOOP R2 L0
        L1: RETURN R1 1
    */

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a)
            return a + 1
        end

        local function caller(n)
            local sum = 0
            for i = 1, n do
                sum = sum + inlinee(i)
            end
            return sum
        end
    )"),
        R"(
LOADK R1 K0 [0]
LOADK R4 K1 [1]
MOVE R2 R0
LOADN R3 1
FORNPREP R2 L3
L0: GETUPVAL R5 U0
MOVE R6 R4
CMPPROTO R5 #0 L1
LOADK R8 K1 [1]
ADD R7 R6 R8
MOVE R5 R7
JUMP L2
L1: CALLFB R5 1 1 [-1]
L2: ADD R1 R1 R5
FORNLOOP R2 L0
L3: RETURN R1 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants")
{

    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a, b)
            return a + b
        end

        local function caller(x)
            local result = inlinee(5, 42)
            return result + 2
        end
    )",
        0,
        true
    );

    // The inlined ADD (5+42) folds to LOADK 47, and the MOVE copying it also folds.
    // The second ADD (result+2) cannot fold because R1 merges from both the inlined path (constant 47) and the CALLFB fallback path
    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R1 U0
LOADK R2 K0 [5]
LOADK R3 K1 [42]
CMPPROTO R1 #0 L0
LOADK R4 K3 [47]
LOADK R1 K3 [47]
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: ADDK R2 R1 K2 [2]
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_chained")
{

    // Multiple arithmetic ops that should all fold
    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a, b)
            return (a + b) * 2
        end

        local function caller(x)
            local result = inlinee(10, 11)
            return result + x
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R1 U0
LOADK R2 K0 [10]
LOADK R3 K1 [11]
CMPPROTO R1 #0 L0
LOADK R5 K3 [21]
LOADK R6 K2 [2]
LOADK R4 K4 [42]
LOADK R1 K4 [42]
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: ADD R2 R1 R0
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_div_by_zero")
{

    // Division by zero should fold to inf
    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a, b)
            return a / b
        end

        local function caller(x)
            local result = inlinee(10, 0)
            return result + x
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R1 U0
LOADK R2 K0 [10]
LOADK R3 K1 [0]
CMPPROTO R1 #0 L0
LOADK R4 K2 [inf]
LOADK R1 K2 [inf]
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: ADD R2 R1 R0
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_with_branch")
{

    std::string result = inlineAndPrint(
        R"(
            local function inlinee(a)
                if a then
                    return 1
                else
                    return 2
                end
            end

            local function caller()
                local t = true
                local res = inlinee(t)
                return res
            end
            )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
LOADB R0 1
GETUPVAL R1 U0
LOADB R2 1
CMPPROTO R1 #0 L0
LOADK R3 K0 [1]
LOADK R1 K0 [1]
RETURN R1 1
L0: CALLFB R1 1 1 [-1]
RETURN R1 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_with_branches")
{

    std::string result = inlineAndPrint(
        R"(
            local function inlinee(a)
                if a then
                    if a > 1 then
                        return 3
                    else
                        return 1
                    end
                else
                    return 2
                end
            end

            local function caller()
                local res = inlinee(5)
                return res
            end
            )",
        0,
        true
    );

    REQUIRE_EQ("\n" + result, R"(
GETUPVAL R0 U0
LOADK R1 K0 [5]
CMPPROTO R0 #0 L0
LOADK R2 K1 [1]
LOADK R2 K2 [3]
LOADK R0 K2 [3]
RETURN R0 1
L0: CALLFB R0 1 1 [-1]
RETURN R0 1
)");
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_with_for_loop")
{

    std::string result = inlineAndPrint(
        R"(
            local function inlinee(a)
                local sum = 0
                for i = 1, a do
                    sum = sum + i
                end
                return sum
            end

            local function caller()
                local t = 10
                local res = inlinee(t)
                return res
            end
            )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
LOADK R0 K0 [10]
GETUPVAL R1 U0
LOADK R2 K0 [10]
CMPPROTO R1 #0 L2
LOADK R3 K1 [0]
LOADK R6 K2 [1]
LOADK R4 K0 [10]
LOADN R5 1
FORNPREP R4 L1
L0: ADD R3 R3 R6
FORNLOOP R4 L0
L1: MOVE R1 R3
RETURN R1 1
L2: CALLFB R1 1 1 [-1]
RETURN R1 1
)"
    );
}

// tests JUMPIF(NOT)LT path in evaluateComparisonCondition
TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_prunes_ordering_branch")
{

    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a, b)
            if a < b then
                return a
            end
            return b
        end

        local function caller()
            local res = inlinee(3, 10)
            return res
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R0 U0
LOADK R1 K0 [3]
LOADK R2 K1 [10]
CMPPROTO R0 #0 L0
LOADK R0 K0 [3]
RETURN R0 1
L0: CALLFB R0 2 1 [-1]
RETURN R0 1
)"
    );
}

// JUMPIFEQ equality comparison folding
TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_prunes_equality_branch")
{

    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a, b)
            if a == b then
                return 1
            end
            return 2
        end

        local function caller()
            local res = inlinee(7, 7)
            return res
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R0 U0
LOADK R1 K0 [7]
LOADK R2 K0 [7]
CMPPROTO R0 #0 L0
LOADK R3 K1 [1]
LOADK R0 K1 [1]
RETURN R0 1
L0: CALLFB R0 2 1 [-1]
RETURN R0 1
)"
    );
}

// constant string argument compared against a string literal tests evaluateXeqkCondition
TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_string_equality")
{

    std::string result = inlineAndPrint(
        R"(
        local function inlinee(s)
            if s == "yes" then
                return 1
            end
            return 0
        end

        local function caller()
            local res = inlinee("yes")
            return res
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R0 U0
LOADK R1 K0 ['yes']
CMPPROTO R0 #0 L0
LOADK R2 K0 ['yes']
LOADK R2 K1 [1]
LOADK R0 K1 [1]
RETURN R0 1
L0: CALLFB R0 1 1 [-1]
RETURN R0 1
)"
    );
}

// the missing parameter is treated as a LOADNIL, which SCCP can fold to prune `return 1`
TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_constants_nil_argument")
{

    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a)
            if a == nil then
                return 0
            end
            return 1
        end

        local function caller()
            local res = inlinee()
            return res
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R0 U0
CMPPROTO R0 #0 L0
LOADNIL R1
LOADNIL R2
LOADK R2 K0 [0]
LOADK R0 K0 [0]
RETURN R0 1
L0: CALLFB R0 0 1 [-1]
RETURN R0 1
)"
    );
}

//  when the caller passes runtime values, no operand is constant, so the inlined ADD must survive unfolded
TEST_CASE_FIXTURE(BytecodeInlinerFixture, "does_not_fold_runtime_arguments")
{

    std::string result = inlineAndPrint(
        R"(
        local function inlinee(a, b)
            return a + b
        end

        local function caller(x, y)
            local res = inlinee(x, y)
            return res
        end
    )",
        0,
        true
    );

    REQUIRE_EQ(
        "\n" + result,
        R"(
GETUPVAL R2 U0
MOVE R3 R0
MOVE R4 R1
CMPPROTO R2 #0 L0
ADD R5 R3 R4
MOVE R2 R5
RETURN R2 1
L0: CALLFB R2 2 1 [-1]
RETURN R2 1
)"
    );
}

// Regression for the SCCP loop-exit phi fix
// A register defined inside a loop and used several blocks downstream of the loop exit must resolve through a loop-exit phi, not the pre-loop LOADNIL
// Without the phi, SCCP sees a constant nil for `y` and folds `if not y` the wrong way
// In the cdx benchmark this caused infinite recursion
TEST_CASE_FIXTURE(BytecodeInlinerFixture, "graph_builds_loop_exit_phi_for_downstream_use")
{
    // `y` is initialized to nil before the loop, reassigned inside it, and tested only after several intervening blocks (`local z`, `if flag`), so
    // the use is downstream of the loop exit rather than in an immediate successor
    std::vector<CompTimeBcFunction> graphs = buildGraphs(R"(
        function treeInsertLike(root, key, flag)
            local y = nil
            local x = root
            while x do
                y = x
                local cmp = key - x.k
                if cmp < 0 then
                    x = x.left
                elseif cmp > 0 then
                    x = x.right
                else
                    return "found"
                end
            end
            local z = { k = key }
            if flag then
                z.tag = 1
            else
                z.tag = 2
            end
            if not y then
                return "root"
            else
                return "child"
            end
        end
    )");

    // pick the one that actually contains a loop
    CompTimeBcFunction* loopFn = nullptr;
    BcOp header;
    for (CompTimeBcFunction& fn : graphs)
    {
        for (uint32_t bi = 0; bi < fn.blocks.size() && !loopFn; bi++)
        {
            for (const BcBlockEdge& e : fn.blocks[bi].predecessors)
            {
                if (e.kind == BcBlockEdgeKind::Loop)
                {
                    loopFn = &fn;
                    header = BcOp{BcOpKind::Block, bi};
                    break;
                }
            }
        }
    }
    REQUIRE(loopFn != nullptr);

    auto isLoadNil = [&](BcOp op)
    {
        return op.kind == BcOpKind::Inst && loopFn->instOp(op).op == LOP_LOADNIL;
    };

    // the exit phi for `y` (LOADNIL merged with the in-loop MOVE) is anchored in the loop header
    bool headerHasExitPhi = false;
    for (BcOp phiOp : loopFn->blockOp(header).phis) // NOLINT
    {
        BcPhi& phi = loopFn->phiOp(phiOp);
        if (phi.ops.size() >= 2 && std::any_of(phi.ops.begin(), phi.ops.end(), isLoadNil))
            headerHasExitPhi = true;
    }
    CHECK(headerHasExitPhi);

    // the only LOADNIL is `y = nil`, and should not exist after the fix
    for (uint32_t bi = 0; bi < loopFn->blocks.size(); bi++)
        for (BcOp instOp : loopFn->blocks[bi].ops)
        {
            BcInst& inst = loopFn->instOp(instOp);
            if (inst.op != LOP_JUMPIF && inst.op != LOP_JUMPIFNOT)
                continue;
            for (BcOp in : inst.ops)
                CHECK_FALSE(isLoadNil(in));
        }
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "empty_inlinee_with_vararg")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, ...)
        end

        local function caller()
            return {inlinee, (inlinee())}
        end
    )"),
        R"(
NEWTABLE R0 0 2
GETUPVAL R1 U0
GETUPVAL R2 U0
CMPPROTO R2 #0 L0
LOADNIL R3
MOVE R4 R3
LOADNIL R2
JUMP L1
L0: CALLFB R2 0 1 [-1]
L1: SETLIST R0 R1 2 [1]
RETURN R0 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "empty_varargs_sequence_in_setlist")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(...)
            return {...}
        end

        local function caller()
            inlinee()
        end
    )"),
        R"(
GETUPVAL R0 U0
CMPPROTO R0 #0 L0
NEWTABLE R1 0 0
MOVE R0 R1
RETURN R0 0
L0: CALLFB R0 0 0 [-1]
RETURN R0 0
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "empty_varargs_sequence_in_for_loop")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, ...)
            for _ in ... do
                pcall += _
            end
        end

        local function caller()
            inlinee()
        end
    )"),
        R"(
GETUPVAL R0 U0
CMPPROTO R0 #0 L2
LOADNIL R1
MOVE R2 R1
LOADNIL R3
LOADNIL R4
LOADNIL R5
FORGPREP R3 L1
L0: GETGLOBAL R8 K0 ['pcall']
ADD R8 R8 R6
SETGLOBAL R8 K0 ['pcall']
L1: FORGLOOP R3 L0 1
RETURN R0 0
L2: CALLFB R0 0 0 [-1]
RETURN R0 0
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "vararg_in_loops_phi")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
            local function inlinee(...)
                repeat
                    local a = ...
                    while a do break end
                until false
            end

            local function caller()
                inlinee()
            end
    )"),
        R"(
GETUPVAL R0 U0
CMPPROTO R0 #0 L3
L0: LOADNIL R1
L1: JUMPIFNOT R1 L2
JUMP L2
JUMPBACK L1
L2: LOADB R2 0
JUMPIF R2 L4
JUMPBACK L0
RETURN R0 0
L3: CALLFB R0 0 0 [-1]
L4: RETURN R0 0
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_removes_unreachable_closeupvals_block")
{

    std::vector<CompTimeBcFunction> graphs = buildGraphs(R"(
        local function caller()
            local f = function() end
            while true do
                local cap = function() f = f end
                f()
            end
        end
        caller()
    )");

    CompTimeBcFunction* caller = nullptr;
    for (CompTimeBcFunction& fn : graphs)
        if (fn.debugname == "caller")
            caller = &fn;
    REQUIRE(caller);

    BcVmConstImpl impl(*caller);
    Bytecode::foldConstants(*caller, impl);

    CHECK_EQ(
        "\n" + toString(*caller, true),
        R"(
; function caller() line 2 maxstacksize: 3 upvalues: 0 flags: 8
; feedback slot 0: CALLTARGET %4
bb_0 (entry):
; successors: bb_2 [fallthrough], bb_2 [loop]
  %0 = DUPCLOSURE K0 (0)                                     ; uses: phi.0, phi.0, %2, %3

bb_2:
; predecessors: bb_0 [fallthrough], bb_0 [loop]
  %1 = NEWCLOSURE P1
  %2 = CAPTURE 1, %0, 0
  %3 = MOVE %0                                               ; uses: %4
  %4 = CALLFB 0, 0, 0, %3
  %5 = JUMPBACK bb_2

bb_1 (exit):
; predecessors: bb_3 [fallthrough]
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_removes_unreachable_closeupvals_scc")
{

    std::vector<CompTimeBcFunction> graphs = buildGraphs(R"(
        local function caller(x)
            repeat
                x = nil
                (function(...) end)()
            until x

            repeat
                local y = {}
            until function() y = nil end
        end
        caller()
    )");

    CompTimeBcFunction* caller = nullptr;
    for (CompTimeBcFunction& fn : graphs)
        if (fn.debugname == "caller")
            caller = &fn;
    REQUIRE(caller);

    BcVmConstImpl impl(*caller);
    Bytecode::foldConstants(*caller, impl);

    CHECK_EQ(
        "\n" + toString(*caller, true),
        R"(
; function caller($arg0) line 2 maxstacksize: 3 upvalues: 0 flags: 8
; feedback slot 0: CALLTARGET %2
bb_0 (entry):
; predecessors: bb_3 [loop]
; successors: bb_3 [fallthrough]
  %0 = LOADNIL
  %1 = DUPCLOSURE K0 (0)                                     ; uses: %2
  %2 = CALLFB 0, 0, 0, %1

bb_3:
; predecessors: bb_0 [fallthrough]
; successors: bb_0 [loop]
  %4 = JUMPBACK bb_0

bb_1 (exit):
; predecessors: bb_4 [fallthrough]
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "vararg_projection_in_return_phi")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(R"(
        local function inlinee(a, ...)
            return a and ...
        end

        local function caller(x)
            local r = inlinee(x)
            return r
        end
    )"),
        R"(
GETUPVAL R1 U0
MOVE R2 R0
CMPPROTO R1 #0 L1
MOVE R3 R2
MOVE R4 R3
JUMPIFNOT R4 L0
LOADNIL R4
L0: MOVE R1 R4
RETURN R1 1
L1: CALLFB R1 1 1 [-1]
RETURN R1 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_sub_constant_lhs_is_negation_not_move")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(
                   R"(
        local function inlinee(a, x)
            return a - x
        end
        local function caller(x)
            local r = inlinee(0, x)
            return r + x
        end
    )",
                   0,
                   true
               ),
        R"(
GETUPVAL R1 U0
LOADK R2 K0 [0]
MOVE R3 R0
CMPPROTO R1 #0 L0
SUB R4 R2 R3
MOVE R1 R4
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: ADD R2 R1 R0
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_div_constant_lhs_one_is_reciprocal_not_move")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(
                   R"(
        local function inlinee(a, x)
            return a / x
        end
        local function caller(x)
            local r = inlinee(1, x)
            return r + x
        end
    )",
                   0,
                   true
               ),
        R"(
GETUPVAL R1 U0
LOADK R2 K0 [1]
MOVE R3 R0
CMPPROTO R1 #0 L0
DIV R4 R2 R3
MOVE R1 R4
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: ADD R2 R1 R0
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "fold_jumpxeqkb_bool_immediate_value")
{

    REQUIRE_EQ(
        "\n" + inlineAndPrint(
                   R"(
        local function inlinee(flag)
            if flag == true then return 1 else return 2 end
        end
        local function caller(x)
            local r = inlinee(true)
            return r + x
        end
    )",
                   0,
                   true,
                   1
               ),
        R"(
GETUPVAL R1 U0
LOADB R2 1
CMPPROTO R1 #0 L0
LOADN R3 1
LOADN R1 1
JUMP L1
L0: CALLFB R1 1 1 [-1]
L1: ADD R2 R1 R0
RETURN R2 1
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_removes_inlined_moves")
{
    std::string_view src = R"(
        local function inlinee(a, b)
            return a + (b or 42)
        end

        local function caller(x)
            local value = inlinee(x)
            return value + 2
        end
    )";

    // the copies left by inlining fold into their producer or consumer:
    //
    //   before slot allocation  |  after slot allocation
    //   ------------------------+-------------------------
    //   LOADNIL R3              |  LOADNIL R5
    //   MOVE R5 R3              |
    //   L0: ADD R4 R2 R5        |  L0: ADD R1 R2 R5
    //   MOVE R1 R4              |
    {
        std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(src);
        REQUIRE(result);

        CHECK_EQ("\n" + printFunction(result->second), R"(
GETUPVAL R1 U0
MOVE R2 R0
CMPPROTO R1 #0 L1
LOADNIL R3
MOVE R5 R3
JUMPIF R5 L0
LOADK R5 K1 [42]
L0: ADD R4 R2 R5
MOVE R1 R4
JUMP L2
L1: CALLFB R1 1 1 [-1]
L2: LOADK R3 K0 [2]
ADD R2 R1 R3
RETURN R2 1
)");
    }

    std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(src);
    REQUIRE(result);

    CompTimeBcFunction& caller = result->second;
    size_t movesBefore = countOpcode(caller, LOP_MOVE);
    SlotAllocationResult allocation = allocateSlots(caller);
    REQUIRE(allocation);
    CHECK_EQ(allocation.movesRemoved, 2);
    CHECK_EQ(allocation.frameSizeAfter, caller.maxstacksize);
    CHECK_EQ(countOpcode(caller, LOP_MOVE) + allocation.movesRemoved, movesBefore);

    CHECK_EQ("\n" + printFunction(caller), R"(
GETUPVAL R1 U0
MOVE R2 R0
CMPPROTO R1 #0 L1
LOADNIL R5
JUMPIF R5 L0
LOADK R5 K1 [42]
L0: ADD R1 R2 R5
JUMP L2
L1: CALLFB R1 1 1 [-1]
L2: LOADK R3 K0 [2]
ADD R2 R1 R3
RETURN R2 1
)");
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_preserves_required_parallel_copies")
{
    std::string_view src = R"(
        local function inlinee(a, b)
            local c = a
            a, b = b, c
            return a + b
        end

        local function caller(x)
            local value = inlinee(x, 42)
            return value + 2
        end
    )";

    // the result copy folds into its producer; the swap's parallel-copy cycle below is required and must remain:
    //
    //   before slot allocation  |  after slot allocation
    //   ------------------------+-------------------------
    //   ADD R5 R2 R3            |  ADD R1 R2 R3
    //   MOVE R1 R5              |
    {
        std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(src);
        REQUIRE(result);

        CHECK_EQ("\n" + printFunction(result->second), R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [42]
CMPPROTO R1 #0 L0
MOVE R4 R2
MOVE R2 R3
MOVE R3 R4
ADD R5 R2 R3
MOVE R1 R5
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)");
    }

    std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(src);
    REQUIRE(result);

    CompTimeBcFunction& caller = result->second;
    SlotAllocationResult allocation = allocateSlots(caller);
    REQUIRE(allocation);
    CHECK_EQ(allocation.movesRemoved, 1);

    CHECK_EQ("\n" + printFunction(caller), R"(
GETUPVAL R1 U0
MOVE R2 R0
LOADK R3 K0 [42]
CMPPROTO R1 #0 L0
MOVE R4 R2
MOVE R2 R3
MOVE R3 R4
ADD R1 R2 R3
JUMP L1
L0: CALLFB R1 2 1 [-1]
L1: LOADK R3 K1 [2]
ADD R2 R1 R3
RETURN R2 1
)");
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_keeps_generic_for_key_value_pair_in_frame")
{

    std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(R"(
        local function inlinee(values)
            for _ in values do
            end
        end

        local function caller(x)
            inlinee(x)
            return 1
        end
    )");
    REQUIRE(result);

    // the loop has one unused variable, but the FORGLOOP fast paths still store a key/value pair to R6/R7
    CompTimeBcFunction& caller = result->second;
    REQUIRE(allocateSlots(caller));
    CHECK_GE(caller.maxstacksize, 8);
    CHECK_EQ("\n" + printFunction(caller), R"(
GETUPVAL R1 U0
MOVE R2 R0
CMPPROTO R1 #0 L1
MOVE R3 R2
LOADNIL R4
LOADNIL R5
FORGPREP R3 L0
L0: FORGLOOP R3 L0 1
JUMP L2
L1: CALLFB R1 1 0 [-1]
L2: LOADK R1 K0 [1]
RETURN R1 1
)");
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_keeps_all_generic_for_results_in_frame")
{

    std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(R"(
        local function inlinee(values)
            for first, second, third in values do
                return first, second, third
            end
        end

        local function caller(x)
            local first, second, third = inlinee(x)
            return first or second or third
        end
    )");
    REQUIRE(result);

    CompTimeBcFunction& caller = result->second;
    REQUIRE(allocateSlots(caller));

    // The inlined loop starts at R3 and FORGLOOP writes its third result to R8.
    CHECK_GE(caller.maxstacksize, 9);
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_keeps_unread_call_results_in_frame")
{

    // most results are never read, so inlining materializes no projection for them, yet CALL still writes all five
    std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(R"(
        local function inlinee(a)
            local p, q, r, s, t = os.clock()
        end

        local function caller(x)
            inlinee(x)
        end
    )");
    REQUIRE(result);

    CompTimeBcFunction& caller = result->second;
    REQUIRE(allocateSlots(caller));
    // important that this is maxstacksize = 8
    // if we don't keep the unused projections in mind, maxstacksize becomes 4
    CHECK_EQ(
        "\n" + toString(caller, true),
        R"(
; function caller($arg0) line 6 maxstacksize: 8 upvalues: 1 flags: 0
; feedback slot 0: CALLTARGET %2
; feedback slot 1: CALLTARGET %7
bb_0 (entry):
; successors: bb_4 [fallthrough], bb_2 [branch]
  %0 = GETUPVAL U0                                           ; uses: %2, %4
  %1 = MOVE R0                                               ; uses: %2
  %4 = CMPPROTO %0, 0, bb_2

bb_4:
; predecessors: bb_0 [fallthrough]
; successors: bb_3 [fallthrough]
  %5 = GETGLOBAL 10, K0 ('os')                               ; uses: %6
  %6 = GETTABLEKS %5, 140, K1 ('clock')                      ; uses: %7
  %7 = CALLFB 0, 5, 1, %6

bb_2:
; predecessors: bb_0 [branch]
; successors: bb_3 [fallthrough]
  %2 = CALLFB 1, 0, -1, %0, %1

bb_3:
; predecessors: bb_2 [fallthrough], bb_4 [fallthrough]
; successors: bb_1 [fallthrough]
  %3 = RETURN 0, R0

bb_1 (exit):
; predecessors: bb_3 [fallthrough]
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_keeps_newclass_superclass_apart_from_result")
{
    ScopedFastFlag debugLuauUserDefinedClasses{FFlag::DebugLuauUserDefinedClasses, true};

    std::vector<CompTimeBcFunction> graphs = buildGraphs(
        R"(
        open class Base
            public x
        end
        local t = {x = Base}
        class Derived extends t.x
            public y
        end
        local a, b = Derived.foo, Derived.bar
        t.y = a
        t.z = b
    )",
        1
    );

    bool sawDerivedClass = false;
    for (CompTimeBcFunction& graph : graphs)
    {
        allocateSlots(graph);

        for (const BcBlock& block : graph.blocks)
        {
            if (block.flags & BcBlockFlag::Dead)
                continue;

            for (BcOp instructionOp : block.ops)
            {
                const BcInst& instruction = graph.instOp(instructionOp);
                if (instruction.op != LOP_NEWCLASS || instruction.ops.empty() || instruction.ops[0].kind == BcOpKind::None)
                    continue;

                auto result = graph.regs.find(instructionOp);
                auto super = graph.regs.find(instruction.ops[0]);
                REQUIRE(result != graph.regs.end());
                REQUIRE(super != graph.regs.end());
                CHECK_NE(result->second, super->second);
                sawDerivedClass = true;
            }
        }
    }
    CHECK(sawDerivedClass);
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "slot_allocation_keeps_inlined_namecall_self_in_register")
{
    ScopedFastFlag namecallSelfFromMove{FFlag::LuauInlinerNamecallSelfFromMove, true};

    std::optional<std::pair<CompTimeBcFunction, CompTimeBcFunction>> result = compileAndInline(R"(
        local function inlinee(t, x)
            return t.v + x
        end

        local function caller(x)
            local t = {v = 7, inlinee = inlinee}
            local result = t:inlinee(42)
            return result + 2
        end
    )");
    REQUIRE(result);

    // the inlined body reads self from the MOVE, which the CALLFB operand keeps in place; without the fix slot
    // allocation coalesces the MOVE away and the body reads a register nothing defines on the inlined path
    CompTimeBcFunction& caller = result->second;
    REQUIRE(allocateSlots(caller));
    CHECK_EQ("\n" + printFunction(caller), R"(
DUPTABLE R1 2
LOADK R2 K0 ['v']
LOADK R3 K3 [7]
SETTABLE R3 R1 R2
LOADK R2 K1 ['inlinee']
GETUPVAL R3 U0
SETTABLE R3 R1 R2
LOADK R4 K4 [42]
MOVE R3 R1
GETTABLEKS R2 R3 K1 ['inlinee']
CMPPROTO R2 #0 L0
GETTABLEKS R1 R3 K0 ['v']
ADD R2 R1 R4
JUMP L1
L0: NAMECALL R2 R3 K1 ['inlinee']
CALLFB R2 2 1 [-1]
L1: LOADK R4 K5 [2]
ADD R3 R2 R4
RETURN R3 1
)");
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "folds_inlined_function_with_dead_loop")
{

    auto res = compileAndInline(R"(
        local function inlinee(l0, ...)
            (function(value: Vector3, ...)
                vector.dot({}, "")
            end)("")

            while false do
            end
        end

        local function caller()
            inlinee()
        end
    )");

    REQUIRE(res);

    BcVmConstImpl impl(res->second);
    Bytecode::foldConstants(res->second, impl);

    CHECK(verifyUseConsistency(res->second));
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "feedback_slots_after_inlining")
{

    auto res = compileAndInline(
        R"(
        local function inlinee(x)
            return x + 1
        end

        local function caller(x)
            local a = f()
            local b = inlinee(x)
            local c = g()
            return a, b, c
        end
    )",
        1
    );
    REQUIRE(res);
    REQUIRE_EQ(verifyUseConsistency(res->second), true);

    CHECK_EQ(
        "\n" + toString(res->second, false),
        R"(
; function caller($arg0) line 6 maxstacksize: 7 upvalues: 1 flags: 0
; feedback slot 0: CALLTARGET %1
; feedback slot 1: CALLTARGET %4
; feedback slot 2: CALLTARGET %6
bb_0 (entry):
; successors: bb_4 [fallthrough], bb_2 [branch]
  %0 = GETGLOBAL 135, K0 ('f')
  %1 = CALLFB 0, 1, 0, %0
  %2 = GETUPVAL U0
  %3 = MOVE R0
  %8 = CMPPROTO %2, 0, bb_2

bb_4:
; predecessors: bb_0 [fallthrough]
; successors: bb_3 [fallthrough]
  %9 = LOADK K2 (1)
  %10 = ADD %3, %9
  %12 = MOVE %10

bb_2:
; predecessors: bb_0 [branch]
; successors: bb_3 [fallthrough]
  %4 = CALLFB 1, 1, -1, %2, %3

bb_3:
; predecessors: bb_2 [fallthrough], bb_4 [fallthrough]
; successors: bb_1 [fallthrough]
  phi.0 = %4[0], %12 from bb_4
  %5 = GETGLOBAL 134, K1 ('g')
  %6 = CALLFB 0, 1, 2, %5
  %7 = RETURN 3, %1[0], phi.0, %6[0]

bb_1 (exit):
; predecessors: bb_3 [fallthrough]
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "inlinee_feedback_slots_after_inlining")
{

    auto res = compileAndInline(
        R"(
        local function inlinee(x)
            local y = h()
            return x + y
        end

        local function caller(x)
            local a = f()
            local b = inlinee(x)
            local c = g()
            return a, b, c
        end
    )",
        1
    );
    REQUIRE(res);
    REQUIRE_EQ(verifyUseConsistency(res->second), true);

    CHECK_EQ(
        "\n" + toString(res->second, false),
        R"(
; function caller($arg0) line 7 maxstacksize: 7 upvalues: 1 flags: 0
; feedback slot 0: CALLTARGET %1
; feedback slot 1: CALLTARGET %4
; feedback slot 2: CALLTARGET %6
; feedback slot 3: CALLTARGET %10
bb_0 (entry):
; successors: bb_4 [fallthrough], bb_2 [branch]
  %0 = GETGLOBAL 135, K0 ('f')
  %1 = CALLFB 0, 1, 0, %0
  %2 = GETUPVAL U0
  %3 = MOVE R0
  %8 = CMPPROTO %2, 0, bb_2

bb_4:
; predecessors: bb_0 [fallthrough]
; successors: bb_3 [fallthrough]
  %9 = GETGLOBAL 137, K2 ('h')
  %10 = CALLFB 0, 1, 3, %9
  %11 = ADD %3, %10[0]
  %13 = MOVE %11

bb_2:
; predecessors: bb_0 [branch]
; successors: bb_3 [fallthrough]
  %4 = CALLFB 1, 1, -1, %2, %3

bb_3:
; predecessors: bb_2 [fallthrough], bb_4 [fallthrough]
; successors: bb_1 [fallthrough]
  phi.0 = %4[0], %13 from bb_4
  %5 = GETGLOBAL 134, K1 ('g')
  %6 = CALLFB 0, 1, 2, %5
  %7 = RETURN 3, %1[0], phi.0, %6[0]

bb_1 (exit):
; predecessors: bb_3 [fallthrough]
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "construct_feedback_slot_after_inlining")
{
    ScopedFastFlag debugLuauUserDefinedClasses{FFlag::DebugLuauUserDefinedClasses, true};

    auto res = compileAndInline(R"(
        local class Point
            public x
            public y
        end

        local function inlinee(Class, x)
            local result = Class { x = x, y = 42 }
            return result
        end

        local function caller(x)
            local marker = "caller"
            local value = inlinee(Point, x)
            return marker, value
        end
    )");
    REQUIRE(res);
    REQUIRE_EQ(verifyUseConsistency(res->second), true);

    CHECK_EQ(
        "\n" + toString(res->second, false),
        R"(
; function caller($arg0) line 12 maxstacksize: 11 upvalues: 2 flags: 0
; feedback slot 0: CALLTARGET %4
; feedback slot 1: CONSTRUCT K3 ({...})
bb_0 (entry):
; successors: bb_4 [fallthrough], bb_2 [branch]
  %0 = LOADK K0 ('caller')
  %1 = GETUPVAL U0
  %2 = GETUPVAL U1
  %3 = MOVE R0
  %6 = CMPPROTO %1, 0, bb_2

bb_4:
; predecessors: bb_0 [fallthrough]
; successors: bb_3 [fallthrough]
  %7 = MOVE %2
  %8 = CONSTRUCT %7, 1
  %9 = LOADK K1 ('x')
  %10 = SETTABLE %3, %8, %9
  %11 = LOADK K2 ('y')
  %12 = LOADK K4 (42)
  %13 = SETTABLE %12, %8, %11
  %14 = FINCONSTRUCT %8, 0
  %15 = CALL 1, 1, %7, %8
  %17 = MOVE %15[0]

bb_2:
; predecessors: bb_0 [branch]
; successors: bb_3 [fallthrough]
  %4 = CALLFB 2, 1, -1, %1, %2, %3

bb_3:
; predecessors: bb_2 [fallthrough], bb_4 [fallthrough]
; successors: bb_1 [fallthrough]
  phi.0 = %4[0], %17 from bb_4
  %5 = RETURN 2, %0, phi.0

bb_1 (exit):
; predecessors: bb_3 [fallthrough]
)"
    );
}

TEST_CASE_FIXTURE(BytecodeInlinerFixture, "parser_does_not_reference_removed_phi")
{

    std::vector<CompTimeBcFunction> graphs = buildGraphs(R"(
        local function f7(a8)
            for _ = 0, 4 do
                local function f12() end
                for _ = 0, 4 do
                    local C14 = {}
                    C14.__index = C14
                    setmetatable(C14, { __index = f12 })
                end
            end
            local v20 = { [a8] = function(self) end }
        end
        f7(-1844856569)
    )");

    for (const CompTimeBcFunction& fn : graphs)
    {
        std::optional<std::pair<BcOp, BcOp>> dangling = findDanglingPhiOperand(fn);
        CHECK_MESSAGE(!dangling.has_value(), "phi operand points at a removed phi in function '", fn.debugname, "'");
    }
}

TEST_SUITE_END();
