// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details

#pragma once

#include "TypeGenerators.h"

#include "Luau/Error.h"
#include "Luau/GlobalTypes.h"
#include "Luau/Normalize.h"
#include "Luau/Subtyping.h"
#include "Luau/TypeCheckLimits.h"
#include "Luau/TypeFunctionRuntime.h"
#include "Luau/UnifierSharedState.h"

#include "doctest.h"

#include <utility>

namespace Luau
{

// Use RapidCheck assertions inside the body; report only its final result to doctest.
// Keep REQUIRE outside the lambda expression to avoid macro-expanded bodies in failure output.
template<typename Property>
void checkProperty(const char* name, Property&& property)
{
    const bool passed = rc::check(name, std::forward<Property>(property));
    REQUIRE_MESSAGE(passed, "RapidCheck property: ", doctest::String(name));
}

// Arena-backed inputs must survive RapidCheck's lazy shrinking and failure reporting.
// Keep the fixture alive around rc::check, but construct Subtyping inside its property body
// so result caches do not carry assumptions between trials or shrink attempts.
struct SubtypingPropertyFixture
{
    BuiltinTypes builtinTypes_;
    NotNull<BuiltinTypes> builtinTypes{&builtinTypes_};
    TypeArena arena_;
    NotNull<TypeArena> arena{&arena_};
    TypeCheckLimits limits_;
    NotNull<TypeCheckLimits> limits{&limits_};
    InternalErrorReporter iceReporter_;
    NotNull<InternalErrorReporter> iceReporter{&iceReporter_};
    UnifierSharedState sharedState{iceReporter};
    Normalizer normalizer{arena, builtinTypes, NotNull{&sharedState}, SolverMode::New};
    // GlobalTypes installs the string metatable used by subtyping.
    GlobalTypes globalTypes{builtinTypes, SolverMode::New};
    TypeFunctionRuntime typeFunctionRuntime{iceReporter, limits};
    const ArbitraryType arbitrary{arena, builtinTypes};

    SubtypingPropertyFixture();
};

} // namespace Luau
