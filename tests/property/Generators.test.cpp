// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details

#include "SubtypingPropertyFixture.h"

TEST_SUITE_BEGIN("GeneratorsProperty");

namespace Luau
{

TEST_CASE_FIXTURE(SubtypingPropertyFixture, "testable types")
{
    checkProperty(
        "testable types",
        [this]
        {
            auto check = [](auto&& self, TypeId ty, size_t fuel) -> void
            {
                if (const auto* primitive = get<PrimitiveType>(ty))
                {
                    RC_ASSERT(
                        primitive->type == PrimitiveType::NilType || primitive->type == PrimitiveType::Boolean ||
                        primitive->type == PrimitiveType::String
                    );
                }
                else if (const auto* singleton = get<SingletonType>(ty))
                {
                    RC_ASSERT((get<BooleanSingleton>(singleton) || get<StringSingleton>(singleton)));
                }
                else if (const auto* intersection = get<IntersectionType>(ty))
                {
                    RC_ASSERT(intersection->parts.size() >= 2u);
                    for (TypeId part : intersection->parts)
                        self(self, part, fuel - 1);
                }
                else if (const auto* unionType = get<UnionType>(ty))
                {
                    RC_ASSERT(fuel > 0u);
                    RC_ASSERT(unionType->options.size() >= 2u);
                    for (TypeId option : unionType->options)
                        self(self, option, fuel - 1);
                }
                else if (const auto* negation = get<NegationType>(ty))
                {
                    self(self, negation->ty, fuel - 1);
                }
                else
                    RC_ASSERT(0);
            };

            for (size_t fuel : {size_t(0), size_t(1), FUEL})
            {
                TypeId ty = *arbitrary.arbitraryTestableType(fuel).as("testable type");
                check(check, ty, fuel);
            }
        }
    );
}

} // namespace Luau

TEST_SUITE_END();
