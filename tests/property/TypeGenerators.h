// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details

#pragma once

#include "Luau/ToString.h"
#include "Luau/TypeArena.h"

#include "rapidcheck.h"

#include <cstddef>
#include <string>
#include <tuple>
#include <vector>

namespace Luau
{

extern const std::string COMMON_FOODS[20];

inline constexpr size_t FUEL = 5;

} // namespace Luau

namespace rc
{

template <>
struct Arbitrary<Luau::PrimitiveType::Type>
{
    static Gen<Luau::PrimitiveType::Type> arbitrary()
    {
        using Luau::PrimitiveType;
        return gen::element(
            PrimitiveType::NilType,
            PrimitiveType::Boolean,
            PrimitiveType::Number,
            PrimitiveType::String,
            PrimitiveType::Thread,
            PrimitiveType::Function,
            PrimitiveType::Table,
            PrimitiveType::Buffer
        );
    }
};

} // namespace rc

namespace Luau
{

// Stringification hooks for rapidcheck, found by argument-dependent lookup.
void showValue(TypeId ty, std::ostream& os);
void showValue(TypePackId tp, std::ostream& os);

struct TypeGenerationContext
{
    NotNull<TypeArena> arena;
    NotNull<BuiltinTypes> builtinTypes;

    TypeGenerationContext(TypeArena* arena, NotNull<BuiltinTypes> builtinTypes)
        : arena(arena)
        , builtinTypes(builtinTypes)
    {
    }

    // Used to generate cyclic references.
    std::vector<TypeId> mintedTypes;

    TypeId reproduceType();
    std::string arbitraryString();
    TypePackId arbitraryPack(size_t fuel = FUEL);

    // Never consult the general back-reference pool: it may contain non-testable or cyclic types.
    TypeId arbitraryTestableType(size_t fuel = FUEL);
    TypeId arbitraryType(size_t fuel = FUEL);
    TypeId arbitraryTable(size_t fuel = FUEL);
    TypeId arbitrarySupertypeOf(TypeId t, size_t fuel = FUEL);
};

struct ArbitraryType
{
    ArbitraryType(TypeArena* arena, NotNull<BuiltinTypes> builtinTypes)
        : arena(arena)
        , builtinTypes(builtinTypes)
    {
    }

    rc::Gen<TypeId> arbitraryType(size_t fuel = FUEL) const;

    // Generates nil, boolean/string primitives and singletons, or finite unions of them.
    // Zero fuel permits leaves only; the arena and builtins must outlive evaluation and shrinking.
    rc::Gen<TypeId> arbitraryTestableType(size_t fuel = FUEL) const;

    rc::Gen<std::tuple<TypeId, TypeId, TypeId>> arbitrarySubtypeChain() const;

private:
    NotNull<TypeArena> arena;
    NotNull<BuiltinTypes> builtinTypes;
};

} // namespace Luau
