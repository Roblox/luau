// This file is part of the Luau programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Luau/ConstraintSolver.h"

#include "Luau/Anyification.h"
#include "Luau/ApplyTypeFunction.h"
#include "Luau/BuiltinTypeFunctions.h"
#include "Luau/Clone.h"
#include "Luau/Common.h"
#include "Luau/DcrLogger.h"
#include "Luau/DenseHash.h"
#include "Luau/Generalization.h"
#include "Luau/HashUtil.h"
#include "Luau/Instantiation.h"
#include "Luau/Instantiation2.h"
#include "Luau/IterativeTypeVisitor.h"
#include "Luau/Location.h"
#include "Luau/ModuleResolver.h"
#include "Luau/OverloadResolver.h"
#include "Luau/RecursionCounter.h"
#include "Luau/ScopedSeenSet.h"
#include "Luau/Simplify.h"
#include "Luau/TableLiteralInference.h"
#include "Luau/TimeTrace.h"
#include "Luau/ToString.h"
#include "Luau/Type.h"
#include "Luau/TypeFunction.h"
#include "Luau/TypeFwd.h"
#include "Luau/TypePack.h"
#include "Luau/TypeUtils.h"
#include "Luau/Unifier2.h"
#include "Luau/VisitType.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

LUAU_FASTINTVARIABLE(LuauSolverConstraintLimit, 1000)
LUAU_FASTINTVARIABLE(LuauSolverRecursionLimit, 500)

LUAU_FASTFLAGVARIABLE(DebugLuauAssertOnForcedConstraint)
LUAU_FASTFLAGVARIABLE(DebugLuauLogSolver)
LUAU_FASTFLAGVARIABLE(DebugLuauLogBindings)
LUAU_FASTFLAG(DebugLuauUserDefinedClasses)
LUAU_FASTFLAG(LuauCyclicRequireTypeInference)
LUAU_FASTFLAGVARIABLE(LuauTraverseScopeToFunction)
LUAU_FLAGVERSION(LuauTraverseScopeToFunction, 2)
LUAU_FASTFLAGVARIABLE(LuauIterableMetatableSelfReference)
LUAU_FASTFLAGVARIABLE(LuauEqualityConstraintBinds)
LUAU_FASTFLAGVARIABLE(LuauNonreentrantLookupTableProp)
LUAU_FASTFLAG(LuauOneBitAssumedConstraintTracking)
LUAU_FASTFLAGVARIABLE(LuauAssignIndexHandlesUnions)

namespace Luau
{

bool SubtypeConstraintRecord::operator==(const SubtypeConstraintRecord& other) const
{
    return (subTy == other.subTy) && (superTy == other.superTy) && (variance == other.variance);
}

size_t HashSubtypeConstraintRecord::operator()(const SubtypeConstraintRecord& c) const
{
    size_t result = 0;
    hashCombine(result, intptr_t(c.subTy));
    hashCombine(result, intptr_t(c.superTy));
    hashCombine(result, intptr_t(c.variance));
    return result;
}

static void dump(ConstraintSolver* cs, ToStringOptions& opts);

[[maybe_unused]] static void dumpBindings(NotNull<Scope> scope, ToStringOptions& opts)
{
    for (const auto& [k, v] : scope->bindings)
    {
        auto d = toString(v.typeId, opts);
        printf("\t%s : %s\n", k.c_str(), d.c_str());
    }

    for (NotNull<Scope> child : scope->children)
        dumpBindings(child, opts);
}

// used only in asserts
[[maybe_unused]] static bool canMutate(TypeId ty, NotNull<const Constraint> constraint)
{
    if (auto blocked = get<BlockedType>(ty))
    {
        const Constraint* owner = blocked->getOwner();

        LUAU_ASSERT(owner);
        return owner == constraint;
    }

    return true;
}

// used only in asserts
[[maybe_unused]] static bool canMutate(TypePackId tp, NotNull<const Constraint> constraint)
{
    if (auto blocked = get<BlockedTypePack>(tp))
    {
        Constraint* owner = blocked->owner;
        LUAU_ASSERT(owner);
        return owner == constraint;
    }

    return true;
}

std::pair<std::vector<TypeId>, std::vector<TypePackId>> saturateArguments(
    TypeArena* arena,
    NotNull<BuiltinTypes> builtinTypes,
    const TypeFun& fn,
    const std::vector<TypeId>& rawTypeArguments,
    const std::vector<TypePackId>& rawPackArguments
)
{
    std::vector<TypeId> saturatedTypeArguments;
    std::vector<TypeId> extraTypes;
    std::vector<TypePackId> saturatedPackArguments;

    for (size_t i = 0; i < rawTypeArguments.size(); ++i)
    {
        TypeId ty = rawTypeArguments[i];

        if (i < fn.typeParams.size())
            saturatedTypeArguments.push_back(ty);
        else
            extraTypes.push_back(ty);
    }

    // If we collected extra types, put them in a type pack now. This case is
    // mutually exclusive with the type pack -> type conversion we do below:
    // extraTypes will only have elements in it if we have more types than we
    // have parameter slots for them to go into.
    if (!extraTypes.empty() && !fn.typePackParams.empty())
    {
        saturatedPackArguments.push_back(arena->addTypePack(extraTypes));
    }

    for (size_t i = 0; i < rawPackArguments.size(); ++i)
    {
        TypePackId tp = rawPackArguments[i];

        // If we are short on regular type saturatedTypeArguments and we have a single
        // element type pack, we can decompose that to the type it contains and
        // use that as a type parameter.
        if (saturatedTypeArguments.size() < fn.typeParams.size() && size(tp) == 1 && finite(tp) && first(tp) && saturatedPackArguments.empty())
        {
            saturatedTypeArguments.push_back(*first(tp));
        }
        else if (saturatedPackArguments.size() < fn.typePackParams.size())
        {
            saturatedPackArguments.push_back(tp);
        }
    }

    size_t typesProvided = saturatedTypeArguments.size();
    size_t typesRequired = fn.typeParams.size();

    size_t packsProvided = saturatedPackArguments.size();
    size_t packsRequired = fn.typePackParams.size();

    // Extra types should be accumulated in extraTypes, not saturatedTypeArguments. Extra
    // packs will be accumulated in saturatedPackArguments, so we don't have an
    // assertion for that.
    LUAU_ASSERT(typesProvided <= typesRequired);

    // If we didn't provide enough types, but we did provide a type pack, we
    // don't want to use defaults. The rationale for this is that if the user
    // provides a pack but doesn't provide enough types, we want to report an
    // error, rather than simply using the default saturatedTypeArguments, if they exist. If
    // they did provide enough types, but not enough packs, we of course want to
    // use the default packs.
    bool needsDefaults = (typesProvided < typesRequired && packsProvided == 0) || (typesProvided == typesRequired && packsProvided < packsRequired);

    if (needsDefaults)
    {
        // Default types can reference earlier types. It's legal to write
        // something like
        // type T<A, B = A> = (A, B) -> number
        // and we need to respect that. We use an ApplyTypeFunction for this.
        ApplyTypeFunction atf{arena};

        for (size_t i = 0; i < typesProvided; ++i)
            atf.typeArguments[fn.typeParams[i].ty] = saturatedTypeArguments[i];

        for (size_t i = typesProvided; i < typesRequired; ++i)
        {
            TypeId defaultTy = fn.typeParams[i].defaultValue.value_or(nullptr);

            // We will fill this in with the error type later.
            if (!defaultTy)
                break;

            TypeId instantiatedDefault = atf.substitute(defaultTy).value_or(builtinTypes->errorType);
            atf.typeArguments[fn.typeParams[i].ty] = instantiatedDefault;
            saturatedTypeArguments.push_back(instantiatedDefault);
        }

        for (size_t i = 0; i < packsProvided; ++i)
        {
            atf.typePackArguments[fn.typePackParams[i].tp] = saturatedPackArguments[i];
        }

        for (size_t i = packsProvided; i < packsRequired; ++i)
        {
            TypePackId defaultTp = fn.typePackParams[i].defaultValue.value_or(nullptr);

            // We will fill this in with the error type pack later.
            if (!defaultTp)
                break;

            TypePackId instantiatedDefault = atf.substitute(defaultTp).value_or(builtinTypes->errorTypePack);
            atf.typePackArguments[fn.typePackParams[i].tp] = instantiatedDefault;
            saturatedPackArguments.push_back(instantiatedDefault);
        }
    }

    // If we didn't create an extra type pack from overflowing parameter packs,
    // and we're still missing a type pack, plug in an empty type pack as the
    // value of the empty packs.
    if (extraTypes.empty() && saturatedPackArguments.size() + 1 == fn.typePackParams.size())
    {
        saturatedPackArguments.push_back(arena->addTypePack({}));
    }

    // We need to have _something_ when we substitute the generic saturatedTypeArguments,
    // even if they're missing, so we use the error type as a filler.
    for (size_t i = saturatedTypeArguments.size(); i < typesRequired; ++i)
    {
        saturatedTypeArguments.push_back(builtinTypes->errorType);
    }

    for (size_t i = saturatedPackArguments.size(); i < packsRequired; ++i)
    {
        saturatedPackArguments.push_back(builtinTypes->errorTypePack);
    }

    for (TypeId& arg : saturatedTypeArguments)
        arg = follow(arg);

    for (TypePackId& pack : saturatedPackArguments)
        pack = follow(pack);

    // At this point, these two conditions should be true. If they aren't we
    // will run into access violations.
    LUAU_ASSERT(saturatedTypeArguments.size() == fn.typeParams.size());
    LUAU_ASSERT(saturatedPackArguments.size() == fn.typePackParams.size());

    return {saturatedTypeArguments, saturatedPackArguments};
}

bool InstantiationSignature::operator==(const InstantiationSignature& rhs) const
{
    return fn == rhs.fn && arguments == rhs.arguments && packArguments == rhs.packArguments;
}

size_t HashInstantiationSignature::operator()(const InstantiationSignature& signature) const
{
    size_t hash = std::hash<TypeId>{}(signature.fn.type);
    for (const GenericTypeDefinition& p : signature.fn.typeParams)
    {
        hash ^= (std::hash<TypeId>{}(p.ty) << 1);
    }

    for (const GenericTypePackDefinition& p : signature.fn.typePackParams)
    {
        hash ^= (std::hash<TypePackId>{}(p.tp) << 1);
    }

    for (const TypeId a : signature.arguments)
    {
        hash ^= (std::hash<TypeId>{}(a) << 1);
    }

    for (const TypePackId a : signature.packArguments)
    {
        hash ^= (std::hash<TypePackId>{}(a) << 1);
    }

    return hash;
}

struct InstantiationQueuer : IterativeTypeVisitor
{
    ConstraintSolver* solver;
    NotNull<Scope> scope;
    Location location;
    std::shared_ptr<ModuleName> moduleName;

    explicit InstantiationQueuer(NotNull<Scope> scope, const Location& location, ConstraintSolver* solver, std::shared_ptr<ModuleName> moduleName)
        : IterativeTypeVisitor("InstantiationQueuer", /* skipBoundTypes */ true)
        , solver(solver)
        , scope(scope)
        , location(location)
        , moduleName(std::move(moduleName))
    {
    }

    bool visit(TypeId ty, const PendingExpansionType& petv) override
    {
        if (!solver->typeAliasesToExpand.contains(ty))
        {
            if (FFlag::LuauCyclicRequireTypeInference)
                solver->typeAliasesToExpand[ty] = solver->pushConstraint(scope, location, TypeAliasExpansionConstraint{ty}, moduleName);
            else
                solver->typeAliasesToExpand[ty] = solver->DEPRECATED_pushConstraint(scope, location, TypeAliasExpansionConstraint{ty});
        }

        return false;
    }

    bool visit(TypeId ty, const TypeFunctionInstanceType&) override
    {
        if (!solver->typeFunctionsToFinalize.contains(ty))
        {
            if (FFlag::LuauCyclicRequireTypeInference)
                solver->typeFunctionsToFinalize[ty] = solver->pushConstraint(scope, location, ReduceConstraint{ty}, moduleName);
            else
                solver->typeFunctionsToFinalize[ty] = solver->DEPRECATED_pushConstraint(scope, location, ReduceConstraint{ty});
        }
        return true;
    }

    bool visit(TypeId ty, const ExternType& etv) override
    {
        return false;
    }
};

struct InfiniteTypeFinder : IterativeTypeVisitor
{
    NotNull<ConstraintSolver> solver;
    const InstantiationSignature& signature;
    NotNull<Scope> scope;
    bool foundInfiniteType = false;

    explicit InfiniteTypeFinder(ConstraintSolver* solver, const InstantiationSignature& signature, NotNull<Scope> scope)
        : IterativeTypeVisitor("InfiniteTypeFinder", /* skipBoundTypes */ true)
        , solver(solver)
        , signature(signature)
        , scope(scope)
    {
    }

    bool visit(TypeId ty) override
    {
        return !foundInfiniteType;
    }

    bool visit(TypeId ty, const PendingExpansionType& petv) override
    {
        if (foundInfiniteType)
            return false;

        const std::optional<TypeFun> tf =
            petv.prefix ? scope->lookupImportedType(petv.prefix->value, petv.name.value) : scope->lookupType(petv.name.value);

        if (!tf)
            return true;

        // If `tf->type` is different from `signature.fn.type` then we
        // have two different type aliases.
        if (follow(tf->type) != follow(signature.fn.type))
            return true;

        // We want to check that the arguments to this pending expansion
        // type are exactly the generic arguments provided.
        for (size_t i = 0; i < std::min(petv.typeArguments.size(), tf->typeParams.size()); ++i)
        {
            auto pendingTypeArg = follow(petv.typeArguments[i]);
            auto tfTypeParam = follow(tf->typeParams[i].ty);
            if (is<ErrorType>(pendingTypeArg) || is<ErrorType>(tfTypeParam))
                continue;

            if (pendingTypeArg != tfTypeParam)
            {
                foundInfiniteType = true;
                return false;
            }
        }

        // Ditto with packs.
        for (size_t i = 0; i < std::min(petv.packArguments.size(), tf->typePackParams.size()); ++i)
        {
            if (petv.packArguments[i] != tf->typePackParams[i].tp)
            {
                foundInfiniteType = true;
                return false;
            }
        }

        return false;
    }
};


ConstraintSolver::ConstraintSolver(
    NotNull<Normalizer> normalizer,
    NotNull<TypeFunctionRuntime> typeFunctionRuntime,
    ModulePtr module,
    NotNull<ModuleResolver> moduleResolver,
    std::vector<RequireCycle> requireCycles,
    DcrLogger* logger,
    NotNull<const DataFlowGraph> dfg,
    TypeCheckLimits limits,
    ConstraintSet constraintSet_,
    NotNull<ConstraintGraph> cgraph,
    NotNull<Subtyping> subtyping
)
    : arena(normalizer->arena)
    , builtinTypes(normalizer->builtinTypes)
    , normalizer(normalizer)
    , typeFunctionRuntime(typeFunctionRuntime)
    , constraintSet(std::move(constraintSet_))
    , constraints(borrowConstraints(FFlag::LuauCyclicRequireTypeInference ? cgraph->constraints : constraintSet.constraints))
    , scopeToFunction(FFlag::LuauCyclicRequireTypeInference ? NotNull{&cgraph->scopeToFunction} : NotNull{&constraintSet.scopeToFunction})
    , rootScope(constraintSet.rootScope)
    , module(std::move(module))
    , representativeModuleName(std::make_shared<ModuleName>(this->module->name))
    , dfg(dfg)
    , solverConstraintLimit(FInt::LuauSolverConstraintLimit)
    , moduleResolver(moduleResolver)
    , requireCycles(std::move(requireCycles))
    , logger(logger)
    , limits(std::move(limits))
    , opts{/*exhaustive*/ true}
    , cgraph(cgraph)
    , subtyping(subtyping)
{
    initFreeTypeTracking();
}

ConstraintSolver::ConstraintSolver(
    NotNull<Normalizer> normalizer,
    NotNull<TypeFunctionRuntime> typeFunctionRuntime,
    NotNull<Scope> rootScope,
    std::vector<NotNull<Constraint>> constraints,
    NotNull<DenseHashMap<Scope*, TypeId>> scopeToFunction,
    ModulePtr module,
    NotNull<ModuleResolver> moduleResolver,
    std::vector<RequireCycle> requireCycles,
    DcrLogger* logger,
    NotNull<const DataFlowGraph> dfg,
    TypeCheckLimits limits,
    NotNull<ConstraintGraph> cgraph,
    NotNull<Subtyping> subtyping
)
    : arena(normalizer->arena)
    , builtinTypes(normalizer->builtinTypes)
    , normalizer(normalizer)
    , typeFunctionRuntime(typeFunctionRuntime)
    , constraintSet{rootScope}
    , constraints(std::move(constraints))
    , scopeToFunction(scopeToFunction)
    , rootScope(rootScope)
    , module(std::move(module))
    , representativeModuleName(std::make_shared<ModuleName>(this->module->name))
    , dfg(dfg)
    , solverConstraintLimit(FInt::LuauSolverConstraintLimit)
    , moduleResolver(moduleResolver)
    , requireCycles(std::move(requireCycles))
    , logger(logger)
    , limits(std::move(limits))
    , opts{/*exhaustive*/ true}
    , cgraph(cgraph)
    , subtyping(subtyping)
{
    initFreeTypeTracking();
}

void ConstraintSolver::randomize(unsigned seed)
{
    if (unsolvedConstraints.empty())
        return;

    unsigned int rng = seed;

    for (size_t i = unsolvedConstraints.size() - 1; i > 0; --i)
    {
        // Fisher-Yates shuffle
        size_t j = rng % (i + 1);

        std::swap(unsolvedConstraints[i], unsolvedConstraints[j]);

        // LCG RNG, constants from Numerical Recipes
        // This may occasionally result in skewed shuffles due to distribution properties, but this is a debugging tool so it should be good enough
        rng = rng * 1664525 + 1013904223;
    }
}

void ConstraintSolver::run()
{
    LUAU_TIMETRACE_SCOPE("ConstraintSolver::run", "Typechecking");

    if (isDone())
        return;

    if (FFlag::DebugLuauLogSolver)
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            printf("Starting solver for module %s\n", representativeModuleName->c_str());
        else
            printf("Starting solver for module %s (%s)\n", module->humanReadableName.c_str(), module->name.c_str());
        dump(this, opts);
        printf("Bindings:\n");
        dumpBindings(rootScope, opts);
    }

    if (logger)
    {
        logger->captureInitialSolverState(rootScope, unsolvedConstraints);
    }

    // Free types that have no constraints at all can be generalized right away.
    // TODO CLI-206649: We can fold constraint set into constraint graph.
    TypeIds& freeTypesToProcess = FFlag::LuauCyclicRequireTypeInference ? cgraph->freeTypes : constraintSet.freeTypes;
    for (TypeId ty : freeTypesToProcess)
    {
        if (!cgraph->hasUnsolvedDependencies(ty))
            generalizeOneType(ty);
    }
    freeTypesToProcess.clear();

    if (FFlag::LuauCyclicRequireTypeInference && constraintSet.deferredConstraints.size() == 1)
    {
        unsolvedConstraints.emplace_back(constraintSet.deferredConstraints[0].get());
    }

    auto runSolverPass = [&](bool force)
    {
        bool progress = false;


        size_t i = 0;
        while (i < unsolvedConstraints.size())
        {
            NotNull<const Constraint> c = unsolvedConstraints[i];
            if (!force && cgraph->hasUnsolvedDependencies(c.get()))
            {
                i++;
                continue;
            }
            if (limits.finishTime && TimeTrace::getClock() > *limits.finishTime)
                throwTimeLimitError();
            if (limits.cancellationToken && limits.cancellationToken->requested())
                throwUserCancelError();

            // If we were _given_ a limit, and the current limit has hit zero, ]
            // then early exit from constraint solving.
            if (FInt::LuauSolverConstraintLimit > 0 && solverConstraintLimit == 0)
                break;

            std::string saveMe = FFlag::DebugLuauLogSolver ? toString(*c, opts) : std::string{};
            ConstraintStepSnapshot snapshot;

            if (logger)
            {
                snapshot = logger->prepareStepSnapshot(rootScope, c, force, unsolvedConstraints);
            }

            if (FFlag::DebugLuauAssertOnForcedConstraint)
                LUAU_ASSERT(!force);

            bool success = tryDispatch(c, force);

            progress |= success;

            if (success)
            {
                if (logger)
                    logger->commitStepSnapshot(snapshot);

                auto unblockResult = cgraph->unblockConstraint(c);

                // We need to handle the logger here.
                if (logger)
                    logger->popBlock(c);

                unsolvedConstraints.erase(unsolvedConstraints.begin() + ptrdiff_t(i));

                for (TypeId ty : unblockResult.types)
                {
                    if (!cgraph->hasUnsolvedDependencies(ty))
                    {
                        std::optional<GeneralizeStepSnapshot> snap;
                        if (logger)
                            snap = logger->prepareGeneralizationSnapshot(toString(ty), rootScope, unsolvedConstraints);

                        generalizeOneType(ty);

                        if (logger)
                        {
                            snap->after = toString(ty);
                            logger->commitStepSnapshot(std::move(*snap));
                        }

                        unblock(ty, Location{});
                    }
                }

                // TODO CLI-206534: We never eagerly generalize free type
                // packs. Maybe we should.
                if (FFlag::DebugLuauLogSolver)
                {
                    if (force)
                        printf("Force ");
                    printf("Dispatched\n\t%s\n", saveMe.c_str());

                    if (force)
                    {
                        cgraph->dumpBlocked(c, opts);
                    }

                    dump(this, opts);
                }
            }
            else
                ++i;

            if (force && success)
                return true;
        }

        return progress;
    };

    bool progress = false;
    do
    {
        progress = runSolverPass(false);
        if (!progress)
            progress |= runSolverPass(true);
    } while (progress);

    if (!unsolvedConstraints.empty())
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(ConstraintSolvingIncompleteError{}, Location{}, *representativeModuleName);
        else
            DEPRECATED_reportError(ConstraintSolvingIncompleteError{}, Location{});
    }

    if (FFlag::LuauCyclicRequireTypeInference)
    {
        for (auto& constraint : constraintSet.deferredConstraints)
        {
            if (get<BlockedType>(follow(get<GeneralizationConstraint>(*constraint)->generalizedType)))
                tryDispatch(NotNull{constraint.get()}, true);
        }
    }

    // After we have run all the constraints, type functions should be generalized
    // At this point, we can try to perform one final simplification to suss out
    // whether type functions are truly uninhabited or if they can reduce

    finalizeTypeFunctions();

    if (FFlag::DebugLuauLogSolver || FFlag::DebugLuauLogBindings)
        dumpBindings(rootScope, opts);

    if (logger)
    {
        logger->captureFinalSolverState(rootScope, unsolvedConstraints);
    }
}

void ConstraintSolver::finalizeTypeFunctions()
{
    // At this point, we've generalized. Let's try to finish reducing as much as we can, we'll leave warning to the typechecker
    for (auto [t, constraint] : typeFunctionsToFinalize)
    {
        TypeId ty = follow(t);
        if (get<TypeFunctionInstanceType>(ty))
        {
            TypeFunctionContext context{NotNull{this}, constraint->scope, NotNull{constraint}, subtyping};
            FunctionGraphReductionResult result = reduceTypeFunctions(t, constraint->location, NotNull{&context}, true);

            for (TypeId r : result.reducedTypes)
                unblock(r, constraint->location);
            for (TypePackId r : result.reducedPacks)
                unblock(r, constraint->location);
        }
    }
}

bool ConstraintSolver::isDone() const
{
    return unsolvedConstraints.empty();
}

void ConstraintSolver::initFreeTypeTracking()
{
    for (auto c : this->constraints)
    {
        unsolvedConstraints.emplace_back(c);
        NotNull<const Constraint> borrow{c.get()};

        auto [types, typePacks] = c->getMaybeMutatedTypesIn(arena);

        for (auto ty : types)
        {
            cgraph->addDependencyOf(borrow.get(), ty);
            if (FFlag::DebugLuauLogSolver)
                printf("Type %s depends on constraint %s\n", toString(ty, opts).c_str(), toString(*c, opts).c_str());
        }

        for (auto tp : typePacks)
        {
            cgraph->addDependencyOf(borrow.get(), tp);
            if (FFlag::DebugLuauLogSolver)
                printf("Type pack %s depends on constraint %s\n", toString(tp, opts).c_str(), toString(*c, opts).c_str());
        }
    }
}

namespace
{

std::optional<TypeId> resolvePrimitiveLiteral(const FreeType& ft)
{
    if (!ft.primitiveType)
        return std::nullopt;

    TypeId bindTo = *ft.primitiveType;
    LUAU_ASSERT(is<PrimitiveType>(bindTo));
    TypeId upper = follow(ft.upperBound);

    if (upper != bindTo && maybeSingleton(upper))
        return follow(ft.lowerBound);

    return bindTo;
}

} // namespace


void ConstraintSolver::generalizeOneType(TypeId ty)
{
    ty = follow(ty);
    const FreeType* freeTy = get<FreeType>(ty);

    std::string saveme = FFlag::DebugLuauLogSolver ? toString(ty, opts) : "[FFlag::DebugLuauLogSolver Off]";

    // Some constraints (like prim) will also replace a free type with something
    // concrete. If so, our work is already done.
    if (!freeTy)
        return;

    if (auto bindTo = resolvePrimitiveLiteral(*freeTy); bindTo && ty != *bindTo)
    {
        emplaceType<BoundType>(asMutable(ty), *bindTo);

        if (FFlag::DebugLuauLogSolver)
            printf("Eagerly generalized literal %s (now %s)\n", saveme.c_str(), toString(ty, opts).c_str());

        return;
    }

    TypeId* functionType = nullptr;

    if (FFlag::LuauTraverseScopeToFunction)
    {
        for (auto scope = freeTy->scope; !functionType && scope; scope = scope->parent.get())
            functionType = scopeToFunction->find(scope);
    }
    else
    {
        functionType = scopeToFunction->find(freeTy->scope);
    }

    if (!functionType)
        return;

    std::optional<TypeId> resultTy = generalize(arena, builtinTypes, NotNull{freeTy->scope}, generalizedTypes, *functionType, ty);

    if (FFlag::DebugLuauLogSolver)
    {
        printf(
            "Eagerly generalized %s (now %s)\n\tin function %s\n",
            saveme.c_str(),
            toString(ty, opts).c_str(),
            toString(resultTy.value_or(*functionType), opts).c_str()
        );
    }
}

void ConstraintSolver::bind(NotNull<const Constraint> constraint, TypeId ty, TypeId boundTo)
{
    LUAU_ASSERT(get<BlockedType>(ty) || get<FreeType>(ty) || get<PendingExpansionType>(ty));
    LUAU_ASSERT(canMutate(ty, constraint));

    boundTo = follow(boundTo);

    // This follow shouldn't be needed, but if for some reason we end up
    // with a bound type, we want to also follow it when doing this
    // occurrence check.
    if (follow(ty) == boundTo)
    {
        auto freshTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        emplaceType<BoundType>(asMutable(ty), freshTy);
        trackInteriorFreeType(constraint->scope, freshTy);
        unblock(ty, constraint->location);
        return;
    }

    emplaceType<BoundType>(asMutable(ty), boundTo);

    unblock(ty, constraint->location);
}

void ConstraintSolver::bind(NotNull<const Constraint> constraint, TypePackId tp, TypePackId boundTo)
{
    LUAU_ASSERT(get<BlockedTypePack>(tp) || get<FreeTypePack>(tp));
    LUAU_ASSERT(canMutate(tp, constraint));

    boundTo = follow(boundTo);
    LUAU_ASSERT(tp != boundTo);

    if (occursCheck(tp, boundTo) == OccursCheckResult::Fail)
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(InternalError{"Attempted to create a type pack cycle"}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(InternalError{"Attempted to create a type pack cycle"}, constraint->location);
        emplaceTypePack<BoundTypePack>(asMutable(tp), builtinTypes->errorTypePack);
    }
    else
    {
        emplaceTypePack<BoundTypePack>(asMutable(tp), boundTo);
    }

    unblock(tp, constraint->location);
}

bool ConstraintSolver::tryDispatch(NotNull<const Constraint> constraint, bool force)
{
    LUAU_ASSERT(force || !cgraph->hasUnsolvedDependencies(constraint.get()));
    bool success = false;

    if (auto sc = get<SubtypeConstraint>(*constraint))
        success = tryDispatch(*sc, constraint);
    else if (auto psc = get<PackSubtypeConstraint>(*constraint))
        success = tryDispatch(*psc, constraint);
    else if (auto gc = get<GeneralizationConstraint>(*constraint))
        success = tryDispatch(*gc, constraint);
    else if (auto ic = get<IterableConstraint>(*constraint))
        success = tryDispatch(*ic, constraint);
    else if (auto nc = get<NameConstraint>(*constraint))
        success = tryDispatch(*nc, constraint);
    else if (auto taec = get<TypeAliasExpansionConstraint>(*constraint))
        success = tryDispatch(*taec, constraint);
    else if (auto fcc = get<FunctionCallConstraint>(*constraint))
        success = tryDispatch(*fcc, constraint);
    else if (auto fcc = get<FunctionCheckConstraint>(*constraint))
        success = tryDispatch(*fcc, constraint);
    else if (auto hpc = get<HasPropConstraint>(*constraint))
        success = tryDispatch(*hpc, constraint);
    else if (auto spc = get<HasIndexerConstraint>(*constraint))
        success = tryDispatch(*spc, constraint);
    else if (auto uc = get<AssignPropConstraint>(*constraint))
        success = tryDispatch(*uc, constraint);
    else if (auto uc = get<AssignIndexConstraint>(*constraint))
        success = tryDispatch(*uc, constraint);
    else if (auto uc = get<UnpackConstraint>(*constraint))
        success = tryDispatch(*uc, constraint);
    else if (auto rc = get<ReduceConstraint>(*constraint))
        success = tryDispatch(*rc, constraint, force);
    else if (auto rpc = get<ReducePackConstraint>(*constraint))
        success = tryDispatch(*rpc, constraint);
    else if (auto eqc = get<EqualityConstraint>(*constraint))
        success = tryDispatch(*eqc, constraint);
    else if (auto sc = get<SimplifyConstraint>(*constraint))
        success = tryDispatch(*sc, constraint, force);
    else if (auto pftc = get<PushFunctionTypeConstraint>(*constraint))
        success = tryDispatch(*pftc, constraint);
    else if (auto esgc = get<TypeInstantiationConstraint>(*constraint))
        success = tryDispatch(*esgc, constraint);
    else if (auto ptc = get<PushTypeConstraint>(*constraint))
        success = tryDispatch(*ptc, constraint);
    else
        LUAU_ASSERT(false);

    return success;
}

bool ConstraintSolver::tryDispatch(const SubtypeConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.subType))
        return block(c.subType, constraint);
    else if (isBlocked(c.superType))
        return block(c.superType, constraint);

    unify(constraint, c.subType, c.superType);

    return true;
}

bool ConstraintSolver::tryDispatch(const PackSubtypeConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.subPack))
        return block(c.subPack, constraint);
    else if (isBlocked(c.superPack))
        return block(c.superPack, constraint);

    unify(constraint, c.subPack, c.superPack);

    return true;
}

bool ConstraintSolver::tryDispatch(const GeneralizationConstraint& c, NotNull<const Constraint> constraint)
{
    TypeId generalizedType = follow(c.generalizedType);

    if (isBlocked(c.sourceType))
        return block(c.sourceType, constraint);
    else if (get<PendingExpansionType>(generalizedType))
        return block(generalizedType, constraint);

    std::optional<TypeId> generalizedTy = generalize(NotNull{arena}, builtinTypes, constraint->scope, generalizedTypes, c.sourceType);
    if (!generalizedTy)
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(CodeTooComplex{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(CodeTooComplex{}, constraint->location);
    }

    if (generalizedTy)
    {
        pruneUnnecessaryGenerics(arena, builtinTypes, constraint->scope, generalizedTypes, *generalizedTy);
        if (get<BlockedType>(generalizedType))
            bind(constraint, generalizedType, *generalizedTy);
        else
            unify(constraint, generalizedType, *generalizedTy);

        if (FunctionType* fty = getMutable<FunctionType>(follow(generalizedType)))
        {
            if (c.maybeDeprecatedAttr)
            {
                fty->isDeprecatedFunction = true;
                fty->deprecatedInfo = std::make_shared<AstAttr::DeprecatedInfo>(c.maybeDeprecatedAttr->deprecatedInfo());
            }
        }
    }
    else
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(CodeTooComplex{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(CodeTooComplex{}, constraint->location);
        bind(constraint, c.generalizedType, builtinTypes->errorType);
    }

    // We check if this member is initialized and then access it, but
    // clang-tidy doesn't understand this is safe.
    if (constraint->scope->interiorFreeTypes)
    {
        for (TypeId ty : *constraint->scope->interiorFreeTypes) // NOLINT(bugprone-unchecked-optional-access)
        {
            ty = follow(ty);
            if (auto freeTy = get<FreeType>(ty))
            {
                GeneralizationParams<TypeId> params;
                params.foundOutsideFunctions = true;
                params.useCount = 1;
                params.polarity = freeTy->polarity;
                GeneralizationResult<TypeId> res = generalizeType(arena, builtinTypes, constraint->scope, ty, params);
                if (res.resourceLimitsExceeded)
                {
                    if (FFlag::LuauCyclicRequireTypeInference)
                        reportError(
                            CodeTooComplex{}, constraint->scope->location, *constraint->moduleName
                        ); // FIXME: We don't have a very good location for this.
                    else
                        DEPRECATED_reportError(CodeTooComplex{}, constraint->scope->location); // FIXME: We don't have a very good location for this.
                }
            }
            else if (auto tt = get<TableType>(ty))
                sealTable(constraint->scope, ty);

            unblock(ty, constraint->location);
        }
    }

    if (constraint->scope->interiorFreeTypePacks)
    {
        for (TypePackId tp : *constraint->scope->interiorFreeTypePacks) // NOLINT(bugprone-unchecked-optional-access)
        {
            tp = follow(tp);
            if (auto freeTp = get<FreeTypePack>(tp))
            {
                GeneralizationParams<TypePackId> params;
                params.foundOutsideFunctions = true;
                params.useCount = 1;
                params.polarity = freeTp->polarity;
                LUAU_ASSERT(isKnown(params.polarity));
                generalizeTypePack(arena, builtinTypes, constraint->scope, tp, params);
            }
        }
    }

    if (c.noGenerics)
    {
        if (auto ft = getMutable<FunctionType>(c.sourceType))
        {
            for (TypeId gen : ft->generics)
                asMutable(gen)->ty.emplace<BoundType>(builtinTypes->unknownType);
            ft->generics.clear();

            for (TypePackId gen : ft->genericPacks)
                asMutable(gen)->ty.emplace<BoundTypePack>(builtinTypes->unknownTypePack);
            ft->genericPacks.clear();
        }
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const IterableConstraint& c, NotNull<const Constraint> constraint)
{
    /*
     * for .. in loops can play out in a bunch of different ways depending on
     * the shape of iteratee.
     *
     * iteratee might be:
     *  * (nextFn)
     *  * (nextFn, table)
     *  * (nextFn, table, firstIndex)
     *  * table with a metatable and __index
     *  * table with a metatable and __call but no __index (if the metatable has
     *    both, __index takes precedence)
     *  * table with an indexer but no __index or __call (or no metatable)
     *
     * To dispatch this constraint, we need first to know enough about iteratee
     * to figure out which of the above shapes we are actually working with.
     *
     * If `force` is true and we still do not know, we must flag a warning. Type
     * functions are the fix for this.
     *
     * Since we need to know all of this stuff about the types of the iteratee,
     * we have no choice but for ConstraintSolver to also be the thing that
     * applies constraints to the types of the iterators.
     */

    auto block_ = [&](auto&& t)
    {
        block(t, constraint);
        return false;
    };

    TypePack iterator = extendTypePack(*arena, builtinTypes, c.iterator, 3);
    if (iterator.head.size() < 3 && iterator.tail && isBlocked(*iterator.tail))
        return block_(*iterator.tail);

    {
        bool blocked = false;
        for (TypeId t : iterator.head)
        {
            if (isBlocked(t))
            {
                block(t, constraint);
                blocked = true;
            }
        }

        if (blocked)
            return false;
    }

    if (0 == iterator.head.size())
    {
        for (TypeId ty : c.variables)
            bind(constraint, ty, builtinTypes->errorType);
        return true;
    }

    TypeId nextTy = follow(iterator.head[0]);
    if (get<FreeType>(nextTy))
    {
        TypeId keyTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        TypeId valueTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        trackInteriorFreeType(constraint->scope, keyTy);
        trackInteriorFreeType(constraint->scope, valueTy);
        TypeId tableTy =
            arena->addType(TableType{TableType::Props{}, TableIndexer{keyTy, valueTy}, TypeLevel{}, constraint->scope, TableState::Free});

        trackInteriorFreeType(constraint->scope, tableTy);

        unify(constraint, nextTy, tableTy);

        auto it = begin(c.variables);
        auto endIt = end(c.variables);

        if (it != endIt)
        {
            bind(constraint, *it, keyTy);
            ++it;
        }
        if (it != endIt)
        {
            bind(constraint, *it, valueTy);
            ++it;
        }

        while (it != endIt)
        {
            bind(constraint, *it, builtinTypes->nilType);
            ++it;
        }

        return true;
    }

    if (get<FunctionType>(nextTy))
    {
        TypeId tableTy = builtinTypes->nilType;
        if (iterator.head.size() >= 2)
            tableTy = iterator.head[1];

        return tryDispatchIterableFunction(nextTy, tableTy, c, constraint);
    }

    else
        return tryDispatchIterableTable(iterator.head[0], c, constraint);

    return true;
}

bool ConstraintSolver::tryDispatch(const NameConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.namedType))
        return block(c.namedType, constraint);

    TypeId target = follow(c.namedType);

    if (target->persistent || target->owningArena != arena)
        return true;

    if (std::optional<TypeFun> tf = constraint->scope->lookupType(c.name))
    {
        // We check to see if this type alias violates the recursion restriction
        InstantiationSignature signature{
            *tf,
            c.typeParameters,
            c.typePackParameters,
        };

        InfiniteTypeFinder itf{this, signature, constraint->scope};
        itf.run(target);

        if (itf.foundInfiniteType)
        {
            constraint->scope->invalidTypeAliases[c.name] = constraint->location;
            if (get<BlockedType>(target) || get<FreeType>(target) || get<PendingExpansionType>(target))
                bind(constraint, target, builtinTypes->errorType);
            return true;
        }
    }

    if (TableType* ttv = getMutable<TableType>(target))
    {
        if (c.synthetic && !ttv->name)
            ttv->syntheticName = c.name;
        else
        {
            ttv->name = c.name;
            ttv->instantiatedTypeParams = c.typeParameters;
            ttv->instantiatedTypePackParams = c.typePackParameters;
        }
    }
    else if (MetatableType* mtv = getMutable<MetatableType>(target))
        mtv->syntheticName = c.name;
    else if (get<IntersectionType>(target) || get<UnionType>(target))
    {
        // nothing (yet)
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const TypeAliasExpansionConstraint& c, NotNull<const Constraint> constraint)
{
    const PendingExpansionType* petv = get<PendingExpansionType>(follow(c.target));
    if (!petv)
    {
        unblock(c.target, constraint->location); // TODO: do we need this? any re-entrancy?
        return true;
    }

    auto bindResult = [this, &c, constraint](TypeId result)
    {
        auto cTarget = follow(c.target);
        LUAU_ASSERT(get<PendingExpansionType>(cTarget));
        // We do this check here to ensure that we don't bind an alias to itself
        if (occursCheck(cTarget, result))
        {
            if (FFlag::LuauCyclicRequireTypeInference)
                reportError(OccursCheckFailed{}, constraint->location, *constraint->moduleName);
            else
                DEPRECATED_reportError(OccursCheckFailed{}, constraint->location);
            bind(constraint, cTarget, builtinTypes->errorType);
        }
        else
        {
            bind(constraint, cTarget, result);
        }
    };

    std::optional<TypeFun> tf = (petv->prefix) ? constraint->scope->lookupImportedType(petv->prefix->value, petv->name.value)
                                               : constraint->scope->lookupType(petv->name.value);

    if (!tf.has_value())
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(UnknownSymbol{petv->name.value, UnknownSymbol::Context::Type}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(UnknownSymbol{petv->name.value, UnknownSymbol::Context::Type}, constraint->location);
        bindResult(builtinTypes->errorType);
        return true;
    }

    // If the type function itself is still blocked, we have to wait for it
    // Not using 'isBlocked' as this constraint has special handling of pending and TypeFunctionInstanceType
    if (get<BlockedType>(follow(tf->type)))
        return block(tf->type, constraint);

    // Adding ReduceConstraint on type function for the constraint solver
    if (const TypeFunctionInstanceType* tfit = get<TypeFunctionInstanceType>(follow(tf->type)))
    {
        TypeId toReduce = follow(tf->type);

        // If the type function instance belongs to a different arena (e.g. imported
        // from another module), we must create a fresh copy in our arena so that
        // the reducer can mutate it during reduction.
        if (toReduce->owningArena != arena)
        {
            toReduce = arena->addType(
                TypeFunctionInstanceType{
                    tfit->function,
                    tfit->typeArguments,
                    tfit->packArguments,
                    tfit->userFuncName,
                    tfit->userFuncData,
                }
            );

            if (FFlag::LuauCyclicRequireTypeInference)
                pushConstraint(NotNull(constraint->scope.get()), constraint->location, ReduceConstraint{toReduce}, constraint->moduleName);
            else
                DEPRECATED_pushConstraint(NotNull(constraint->scope.get()), constraint->location, ReduceConstraint{toReduce});

            if (tf->typeParams.empty() && tf->typePackParams.empty())
            {
                bindResult(toReduce);
                return true;
            }
        }
        else
        {
            if (FFlag::LuauCyclicRequireTypeInference)
                pushConstraint(NotNull(constraint->scope.get()), constraint->location, ReduceConstraint{toReduce}, constraint->moduleName);
            else
                DEPRECATED_pushConstraint(NotNull(constraint->scope.get()), constraint->location, ReduceConstraint{toReduce});
        }
    }

    // Due to how pending expansion types and TypeFun's are created
    // If this check passes, we have created a cyclic / corecursive type alias
    // of size 0
    TypeId lhs = follow(c.target);
    TypeId rhs = tf->type;
    if (occursCheck(lhs, rhs))
    {
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(OccursCheckFailed{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(OccursCheckFailed{}, constraint->location);
        bindResult(builtinTypes->errorType);
        return true;
    }

    // If there are no parameters to the type function we can just use the type directly
    if (tf->typeParams.empty() && tf->typePackParams.empty())
    {
        bindResult(tf->type);
        return true;
    }

    auto [typeArguments, packArguments] = saturateArguments(arena, builtinTypes, *tf, petv->typeArguments, petv->packArguments);

    bool sameTypes = std::equal(
        typeArguments.begin(),
        typeArguments.end(),
        tf->typeParams.begin(),
        tf->typeParams.end(),
        [](auto&& itp, auto&& p)
        {
            return itp == p.ty;
        }
    );

    bool samePacks = std::equal(
        packArguments.begin(),
        packArguments.end(),
        tf->typePackParams.begin(),
        tf->typePackParams.end(),
        [](auto&& itp, auto&& p)
        {
            return itp == p.tp;
        }
    );

    // If we're instantiating the type with its generic saturatedTypeArguments we are
    // performing the identity substitution. We can just short-circuit and bind
    // to the TypeFun's type.
    if (sameTypes && samePacks)
    {
        bindResult(tf->type);
        return true;
    }

    InstantiationSignature signature{
        *tf,
        typeArguments,
        packArguments,
    };

    // If we use the same signature, we don't need to bother trying to
    // instantiate the alias again, since the instantiation should be
    // deterministic.
    if (TypeId* cached = instantiatedAliases.find(signature))
    {
        bindResult(*cached);
        return true;
    }

    // In order to prevent infinite types from being expanded and causing us to
    // cycle infinitely, we need to scan the type function for cases where we
    // expand the same alias with different type saturatedTypeArguments. See
    // https://github.com/luau-lang/luau/pull/68 for the RFC responsible for
    // this. This is a little nicer than using a recursion limit because we can
    // catch the infinite expansion before actually trying to expand it.
    InfiniteTypeFinder itf{this, signature, constraint->scope};
    itf.run(tf->type);

    if (itf.foundInfiniteType)
    {
        bindResult(builtinTypes->errorType);
        constraint->scope->invalidTypeAliases[petv->name.value] = constraint->location;
        return true;
    }

    // FIXME: this does not actually implement instantiation properly, it puts
    // the values into the _binders_ as well, which is a mess.
    // e.g. `<T...>(T...) -> T...` instantiated with `any` for `T...` becomes
    // `<any>(any) -> any`, where none of these things are _generics_.
    ApplyTypeFunction applyTypeFunction{arena};
    for (size_t i = 0; i < typeArguments.size(); ++i)
    {
        applyTypeFunction.typeArguments[tf->typeParams[i].ty] = typeArguments[i];
    }

    for (size_t i = 0; i < packArguments.size(); ++i)
    {
        applyTypeFunction.typePackArguments[tf->typePackParams[i].tp] = packArguments[i];
    }

    std::optional<TypeId> maybeInstantiated = applyTypeFunction.substitute(tf->type);
    // Note that ApplyTypeFunction::encounteredForwardedType is never set in
    // DCR, because we do not use free types for forward-declared generic
    // aliases.

    if (!maybeInstantiated.has_value())
    {
        // TODO (CLI-56761): Report an error.
        bindResult(builtinTypes->errorType);
        return true;
    }

    TypeId instantiated = *maybeInstantiated;
    TypeId target = follow(instantiated);

    // The application is not recursive, so we need to queue up application of
    // any child type function instantiations within the result in order for it
    // to be complete.
    InstantiationQueuer queuer{constraint->scope, constraint->location, this, constraint->moduleName};

    queuer.run(target);

    // Instantiation arguments might contain pending expansion types as well
    for (TypeId arg : typeArguments)
        queuer.run(arg);
    for (TypePackId arg : packArguments)
        queuer.run(arg);

    if (target->persistent || target->owningArena != arena)
    {
        bindResult(target);
        return true;
    }

    // Type function application will happily give us the exact same type if
    // there are e.g. generic saturatedTypeArguments that go unused.
    const TableType* tfTable = getTableType(tf->type);

    bool needsClone = follow(tf->type) == target || (tfTable != nullptr && tfTable == getTableType(target)) ||
                      std::any_of(
                          typeArguments.begin(),
                          typeArguments.end(),
                          [&](const auto& other)
                          {
                              return other == target;
                          }
                      );

    // Only tables have the properties we're trying to set.
    TableType* ttv = getMutableTableType(target);

    if (ttv)
    {
        if (needsClone)
        {
            if (get<MetatableType>(target))
            {
                CloneState cloneState{builtinTypes};
                instantiated = shallowClone(target, *arena.get(), cloneState, true);
                MetatableType* mtv = getMutable<MetatableType>(instantiated);
                mtv->table = shallowClone(mtv->table, *arena.get(), cloneState, true);
                ttv = getMutable<TableType>(mtv->table);
            }
            else if (get<TableType>(target))
            {
                CloneState cloneState{builtinTypes};
                instantiated = shallowClone(target, *arena.get(), cloneState, true);
                ttv = getMutable<TableType>(instantiated);
            }

            target = follow(instantiated);
        }

        // This is a new type - redefine the location.
        ttv->definitionLocation = constraint->location;
        ttv->definitionModuleName = FFlag::LuauCyclicRequireTypeInference ? *constraint->moduleName : module->name;

        ttv->instantiatedTypeParams = typeArguments;
        ttv->instantiatedTypePackParams = packArguments;
    }

    bindResult(target);

    instantiatedAliases[signature] = target;

    return true;
}

void ConstraintSolver::fillInDiscriminantTypes(NotNull<const Constraint> constraint, const std::vector<std::optional<TypeId>>& discriminantTypes)
{
    for (std::optional<TypeId> ty : discriminantTypes)
    {
        if (!ty)
            continue;

        if (isBlocked(*ty))
            // We bind any unused discriminants to the `*no-refine*` type indicating that it can be safely ignored.
            emplaceType<BoundType>(asMutable(follow(*ty)), builtinTypes->noRefineType);

        // We also need to unconditionally unblock these types, otherwise
        // you end up with funky looking "Blocked on *no-refine*."
        unblock(*ty, constraint->location);
    }
}

bool ConstraintSolver::tryDispatch(const FunctionCallConstraint& c, NotNull<const Constraint> constraint)
{
    TypeId fn = follow(c.fn);
    TypePackId argsPack = follow(c.argsPack);
    TypePackId result = follow(c.result);

    if (isBlocked(fn))
        return block(c.fn, constraint);

    if (get<AnyType>(fn))
    {
        emplaceTypePack<BoundTypePack>(asMutable(c.result), builtinTypes->anyTypePack);
        unblock(c.result, constraint->location);
        fillInDiscriminantTypes(constraint, c.discriminantTypes);
        return true;
    }

    // if we're calling an error type, the result is an error type, and that's that.
    if (get<ErrorType>(fn))
    {
        bind(constraint, c.result, builtinTypes->errorTypePack);
        fillInDiscriminantTypes(constraint, c.discriminantTypes);
        return true;
    }

    if (get<NeverType>(fn))
    {
        bind(constraint, c.result, builtinTypes->neverTypePack);
        fillInDiscriminantTypes(constraint, c.discriminantTypes);
        return true;
    }

    auto [argsHead, argsTail] = flatten(argsPack);

    bool blocked = false;
    for (TypeId t : argsHead)
    {
        if (isBlocked(t))
        {
            block(t, constraint);
            blocked = true;
        }
    }

    if (argsTail && isBlocked(*argsTail))
    {
        block(*argsTail, constraint);
        blocked = true;
    }

    if (blocked)
        return false;

    auto collapse = [](const auto* t) -> std::optional<TypeId>
    {
        auto it = begin(t);
        auto endIt = end(t);

        if (it == endIt)
            return std::nullopt;

        TypeId fst = follow(*it);
        while (it != endIt)
        {
            if (follow(*it) != fst)
                return std::nullopt;
            ++it;
        }

        return fst;
    };

    // Sometimes the `fn` type is a union/intersection, but whose constituents are all the same pointer.
    if (auto ut = get<UnionType>(fn))
        fn = collapse(ut).value_or(fn);
    else if (auto it = get<IntersectionType>(fn))
        fn = collapse(it).value_or(fn);

    bool usedMagic = false;

    const FunctionType* ftv = get<FunctionType>(fn);
    if (ftv)
    {
        if (ftv->magic && c.callSite)
        {
            usedMagic = ftv->magic->infer(MagicFunctionCallContext{NotNull{this}, constraint, NotNull{c.callSite}, c.argsPack, result});
            ftv->magic->refine(MagicRefinementContext{constraint->scope, c.callSite, c.discriminantTypes});
        }
    }

    if (!c.typeArguments.empty() || !c.typePackArguments.empty())
    {
        fn = instantiateFunctionType(c.fn, c.typeArguments, c.typePackArguments, constraint->scope, constraint->location);
    }

    fillInDiscriminantTypes(constraint, c.discriminantTypes);

    OverloadResolver resolver{
        builtinTypes,
        NotNull{arena},
        normalizer,
        typeFunctionRuntime,
        constraint->scope,
        NotNull{&iceReporter},
        NotNull{&limits},
        constraint->location
    };

    TypeId overloadToUse = fn;

    // If the function we have is already a function type, then there's no
    // point in trying to do overload selection: we're just wasting CPU.
    if (!is<FunctionType>(fn))
    {
        auto res = resolver.resolveOverload(
            fn,
            argsPack,
            c.callSite ? c.callSite->func->location : Location{},
            /* useFreeTypeBounds */ true
        );

        // For now we never retry as it's prohibitively expensive.
        auto [overload, constraints, _shouldRetry] = res.getUnambiguousOverload();

        LUAU_ASSERT(!FFlag::LuauOneBitAssumedConstraintTracking || constraints.empty());

        if (overload)
        {
            // NOTE: We may need to enqueue constraints here.
            overloadToUse = *overload;
        }
        else
        {
            // If we fail to select an unambiguous overload then unify the
            // result with error and move on.
            bind(constraint, c.result, builtinTypes->errorTypePack);
            return true;
        }

        if (res.metamethods.contains(overloadToUse))
            argsPack = arena->addTypePack(TypePack{{fn}, argsPack});
    }


    TypePackId retTp = arena->freshTypePack(constraint->scope, Polarity::Positive);
    trackInteriorFreeTypePack(constraint->scope, retTp);

    TypeId inferredTy = arena->addType(FunctionType{TypeLevel{}, argsPack, retTp});

    Unifier2 u2{NotNull{arena}, builtinTypes, constraint->scope, NotNull{&iceReporter}};

    // TODO: This should probably use ConstraintSolver::unify
    const UnifyResult unifyResult = u2.unify(overloadToUse, inferredTy);

    for (TypeId freeTy : u2.newFreshTypes)
        trackInteriorFreeType(constraint->scope, freeTy);
    for (TypePackId freeTp : u2.newFreshTypePacks)
        trackInteriorFreeTypePack(constraint->scope, freeTp);

    if (!u2.genericSubstitutions.empty() || !u2.genericPackSubstitutions.empty())
    {
        // FIXME CLI-191965: Consider:
        //
        //  local tbl = {}
        //  for _ in 0..3 do
        //      table.insert(tbl, i)
        //  end
        //  return table.unpack(tbl)
        //
        // When we resolve the constraints for table.unpack, whose
        // type is `<T>( { T } ) -> ...T`, we may not end up with any
        // bounds for `T`. We will create an indexer on `tbl` but not
        // unify it with anything. This is incorrect, and causes
        // us to store a resolved overloaded type of
        // `( { unknown } ) -> ...unknown`, which errors in type checking.
        //
        // Our solution for now is, if there are no bounds on any
        // generics, we do not store the resolved overload.
        bool hasNonTrivialSubstitution = false;
        for (auto& [_, ty] : u2.genericSubstitutions)
            if (auto ft = get<FreeType>(ty))
                hasNonTrivialSubstitution |= !is<NeverType>(follow(ft->lowerBound)) || !is<UnknownType>(follow(ft->upperBound));

        // If we have generics we can bind *and*
        if (auto overloadAsFn = get<FunctionType>(overloadToUse); overloadAsFn && hasNonTrivialSubstitution)
        {
            CloneState cs{builtinTypes};
            // We want to clone persistent types here, for example if we try to instantiate
            // `table.insert`
            auto clonedTy = shallowClone(overloadToUse, *arena, cs, true);
            auto clonedFn = getMutable<FunctionType>(clonedTy);
            LUAU_ASSERT(clonedFn);
            clonedFn->generics.clear();
            clonedFn->genericPacks.clear();
            if (auto inst = instantiate2(
                    arena,
                    // Intentional copy, could be by reference.
                    std::move(u2.genericSubstitutions),
                    // Intentional copy, could be by reference.
                    std::move(u2.genericPackSubstitutions),
                    subtyping,
                    constraint->scope,
                    clonedTy
                ))
            {
                auto instantiatedFn = get<FunctionType>(inst);
                LUAU_ASSERT(instantiatedFn);
                overloadToUse = *inst;
                retTp = follow(instantiatedFn->retTypes);
            }
            else
            {
                if (FFlag::LuauCyclicRequireTypeInference)
                    reportError(CodeTooComplex{}, constraint->location, *constraint->moduleName);
                else
                    DEPRECATED_reportError(CodeTooComplex{}, constraint->location);
                result = builtinTypes->errorTypePack;
            }
        }
        else
        {
            auto newRetTp = getApproximateReturnTypeForFunctionCall(overloadToUse).value_or(builtinTypes->errorTypePack);

            std::optional<TypePackId> subst = instantiate2(
                arena, std::move(u2.genericSubstitutions), std::move(u2.genericPackSubstitutions), subtyping, constraint->scope, newRetTp
            );

            if (subst)
                retTp = *subst;
            else if (FFlag::LuauCyclicRequireTypeInference)
                reportError(CodeTooComplex{}, constraint->location, *constraint->moduleName);
            else
                DEPRECATED_reportError(CodeTooComplex{}, constraint->location);
        }
    }

    if (!usedMagic)
        bind(constraint, c.result, retTp);

    for (const auto& [expanded, additions] : u2.expandedFreeTypes)
    {
        for (TypeId addition : additions)
            upperBoundContributors[expanded].emplace_back(constraint->location, addition);
    }

    switch (unifyResult)
    {
    case UnifyResult::Ok:
        if (c.callSite)
        {
            // FIXME CLI-192090
            // For now, due to how bidirectional inference of function
            // arguments is implemented, magic functions rely on getting
            // the "inferred" type here.
            (*c.astOverloadResolvedTypes)[c.callSite] = usedMagic ? inferredTy : overloadToUse;
        }
        break;
    case UnifyResult::TooComplex:
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(UnificationTooComplex{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(UnificationTooComplex{}, constraint->location);
        break;
    case UnifyResult::OccursCheckFailed:
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(OccursCheckFailed{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(OccursCheckFailed{}, constraint->location);
        break;
    }

    InstantiationQueuer queuer{constraint->scope, constraint->location, this, constraint->moduleName};
    queuer.run(overloadToUse);
    queuer.run(argsPack);
    queuer.run(result);

    return true;
}

bool ConstraintSolver::tryDispatch(const FunctionCheckConstraint& c, NotNull<const Constraint> constraint)
{
    TypeId fn = follow(c.fn);
    const TypePackId argsPack = follow(c.argsPack);

    if (isBlocked(fn))
        return block(fn, constraint);

    if (isBlocked(argsPack))
        return true;

    // We know the type of the function and the arguments it expects to receive.
    // We also know the TypeIds of the actual arguments that will be passed.
    //
    // Bidirectional type checking: Force those TypeIds to be the expected
    // arguments. If something is incoherent, we'll spot it in type checking.
    //
    // Most important detail: If a function argument is a lambda, we also want
    // to force unannotated argument types of that lambda to be the expected
    // types.

    // FIXME: Bidirectional type checking of overloaded functions is not yet supported.
    const FunctionType* ftv = get<FunctionType>(fn);
    if (!ftv)
        return true;

    DenseHashSet<const void*> genericTypesAndPacks;

    Unifier2 u2{arena, builtinTypes, constraint->scope, NotNull{&iceReporter}};

    for (auto generic : ftv->generics)
    {
        // We may see non-generic types here, for example when evaluating a
        // recursive function call.
        if (auto gty = get<GenericType>(follow(generic)))
            genericTypesAndPacks.insert(generic);
    }

    for (auto genericPack : ftv->genericPacks)
        genericTypesAndPacks.insert(genericPack);

    // If this is a self call, the types will have more elements than the AST call.
    // We don't attempt to perform bidirectional inference on the self type.
    const size_t typeOffset = c.callSite->self ? 1 : 0;

    const std::vector<TypeId> expectedArgs = extendTypePack(*arena, builtinTypes, ftv->argTypes, c.callSite->args.size + typeOffset).head;
    const std::vector<TypeId> argPackHead = flatten(argsPack).first;

    for (size_t i = 0; i < c.callSite->args.size && i + typeOffset < expectedArgs.size() && i + typeOffset < argPackHead.size(); ++i)
    {
        TypeId expectedArgTy = follow(expectedArgs[i + typeOffset]);
        AstExpr* expr = unwrapGroup(c.callSite->args.data[i]);

        PushTypeResult result = pushTypeInto(
            c.astTypes, c.astExpectedTypes, NotNull{this}, constraint, NotNull{&genericTypesAndPacks}, NotNull{&u2}, subtyping, expectedArgTy, expr
        );

        // Consider:
        //
        //  local Direction = { Left = 1, Right = 2 }
        //  type Direction = keyof<Direction>
        //
        //  local function move(dirs: { Direction }) --[[...]] end
        //
        //  move({ "Left", "Right", "Left", "Right" })
        //
        // We need `keyof<Direction>` to reduce prior to inferring that the
        // arguments to `move` must generalize to their lower bounds. This
        // is how we ensure that ordering.
        if (!result.incompleteTypes.empty())
        {
            for (const auto& [newExpectedTy, newTargetTy, newExpr] : result.incompleteTypes)
            {
                NotNull<Constraint> addition =
                    FFlag::LuauCyclicRequireTypeInference
                        ? pushConstraint(
                              constraint->scope,
                              constraint->location,
                              PushTypeConstraint{newExpectedTy, newTargetTy, c.astTypes, c.astExpectedTypes, NotNull{newExpr}},
                              constraint->moduleName
                          )
                        : DEPRECATED_pushConstraint(
                              constraint->scope,
                              constraint->location,
                              PushTypeConstraint{newExpectedTy, newTargetTy, c.astTypes, c.astExpectedTypes, NotNull{newExpr}}
                          );
                inheritBlocks(constraint, addition);
            }
        }
    }

    // Consider:
    //
    //  local Direction = { Left = 1, Right = 2 }
    //  type Direction = keyof<Direction>
    //
    //  local function move(dirs: { Direction }) --[[...]] end
    //
    //  move({ "Left", "Right", "Left", "Right" })
    //
    // We need `keyof<Direction>` to reduce prior to inferring that the
    // arguments to `move` must generalize to their lower bounds. This
    // is how we ensure that ordering.
    for (auto& c : u2.incompleteSubtypes)
    {
        NotNull<Constraint> addition = FFlag::LuauCyclicRequireTypeInference
                                           ? pushConstraint(constraint->scope, constraint->location, std::move(c), constraint->moduleName)
                                           : DEPRECATED_pushConstraint(constraint->scope, constraint->location, std::move(c));
        inheritBlocks(constraint, addition);
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const HasPropConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId subjectType = follow(c.subjectType);
    const TypeId resultType = follow(c.resultType);

    LUAU_ASSERT(get<BlockedType>(resultType));
    LUAU_ASSERT(canMutate(resultType, constraint));

    if (isBlocked(subjectType))
        return block(subjectType, constraint);

    if (const TableType* subjectTable = getTableType(subjectType))
    {
        if (subjectTable->state == TableState::Unsealed && subjectTable->remainingProps > 0 && subjectTable->props.count(c.prop) == 0)
        {
            return block(subjectType, constraint);
        }
    }


    // It doesn't matter whether this type came from an indexer or not.
    auto [blocked, result, _isIndex] =
        FFlag::LuauNonreentrantLookupTableProp
            ? lookupTableProp(constraint, subjectType, c.prop, ValueContext::RValue, c.inConditional, c.suppressSimplification, c.privateField)
            : lookupTableProp_DEPRECATED(
                  constraint, subjectType, c.prop, ValueContext::RValue, c.inConditional, c.suppressSimplification, c.privateField
              );

    if (!blocked.empty())
    {
        for (TypeId blocked : blocked)
            block(blocked, constraint);

        return false;
    }

    bind(constraint, resultType, result.value_or(builtinTypes->anyType));

    return true;
}

bool ConstraintSolver::tryDispatchHasIndexer(
    int& recursionDepth,
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    TypeId indexType,
    TypeId resultType,
    DenseHashSet<TypeId>& seen
)
{
    RecursionLimiter _rl{"ConstraintSolver::tryDispatchHasIndexer", &recursionDepth, FInt::LuauSolverRecursionLimit};

    subjectType = follow(subjectType);
    indexType = follow(indexType);

    if (seen.contains(subjectType))
        return false;
    seen.insert(subjectType);

    LUAU_ASSERT(get<BlockedType>(resultType));
    LUAU_ASSERT(canMutate(resultType, constraint));

    if (get<AnyType>(subjectType))
    {
        bind(constraint, resultType, builtinTypes->anyType);
        return true;
    }

    if (auto ft = getMutable<FreeType>(subjectType))
    {
        if (auto tbl = get<TableType>(follow(ft->upperBound)); tbl && tbl->indexer)
        {
            unify(constraint, indexType, tbl->indexer->indexType);
            bind(constraint, resultType, tbl->indexer->indexResultType);
            return true;
        }
        else if (auto mt = get<MetatableType>(follow(ft->upperBound)))
            return tryDispatchHasIndexer(recursionDepth, constraint, mt->table, indexType, resultType, seen);

        auto freeResult = freshType(arena, builtinTypes, ft->scope, Polarity::Mixed);
        trackInteriorFreeType(ft->scope, freeResult);
        bind(constraint, resultType, freeResult);
        // We expect `resultType` to be followed later, so just reassign it here.
        resultType = freeResult;

        const TableState ubState = TableState::Unsealed;
        TypeId upperBound = arena->addType(TableType{/* props */ {}, TableIndexer{indexType, resultType}, TypeLevel{}, ft->scope, ubState});

        TypeId sr = follow(simplifyIntersection(constraint->scope, constraint->location, ft->upperBound, upperBound));

        if (get<NeverType>(sr))
            bind(constraint, resultType, builtinTypes->errorType);
        else
            ft->upperBound = sr;

        return true;
    }
    else if (auto tt = getMutable<TableType>(subjectType))
    {
        if (auto indexer = tt->indexer)
        {
            unify(constraint, indexType, indexer->indexType);
            bind(constraint, resultType, indexer->indexResultType);
            return true;
        }

        if (tt->state == TableState::Unsealed)
        {
            // FIXME this is greedy.

            auto freeResult = freshType(arena, builtinTypes, tt->scope, Polarity::Mixed);
            trackInteriorFreeType(tt->scope, freeResult);
            bind(constraint, resultType, freeResult);

            tt->indexer = TableIndexer{indexType, resultType};
            return true;
        }
    }
    else if (auto mt = get<MetatableType>(subjectType))
        return tryDispatchHasIndexer(recursionDepth, constraint, mt->table, indexType, resultType, seen);
    else if (auto ct = get<ExternType>(subjectType))
    {
        if (auto indexer = ct->indexer)
        {
            unify(constraint, indexType, indexer->indexType);
            bind(constraint, resultType, indexer->indexResultType);
            return true;
        }
        else if (isString(indexType))
        {
            bind(constraint, resultType, builtinTypes->unknownType);
            return true;
        }
    }
    else if (auto it = get<IntersectionType>(subjectType))
    {
        // Indexing into an intersection of types is roughly akin to overload
        // selection: for every type in the intersection where it is well typed
        // to index into _that_ type, we construct an intersection of said result
        // types.
        IntersectionBuilder ib{arena, builtinTypes};
        bool success = false;

        for (TypeId part : it)
        {
            TypeId r = arena->addType(BlockedType{});
            getMutable<BlockedType>(r)->setOwner(constraint.get());

            bool ok = tryDispatchHasIndexer(recursionDepth, constraint, part, indexType, r, seen);
            // If we've cut a recursive loop short, skip it.
            if (!ok)
                continue;

            r = follow(r);
            if (!get<ErrorType>(r))
            {
                success = true;
                ib.add(r);
            }
        }

        // We need to distinguish between the empty case (there
        // were no valid indexable types) and the bottom type (one of the
        // indexable result types was never). UnionBuilder will opt to
        // only record that its seen a top type as an optimization. we
        // add a flag to distinguish these cases.
        if (success)
            bind(constraint, resultType, ib.build());
        else
            bind(constraint, resultType, builtinTypes->errorType);

        return true;
    }
    else if (auto ut = get<UnionType>(subjectType))
    {
        // Indexing into a union of types means constructing a union of
        // results: we don't know _which_ type it could be.
        UnionBuilder ub{arena, builtinTypes};
        bool success = false;

        for (TypeId option : ut)
        {
            TypeId r = arena->addType(BlockedType{});
            getMutable<BlockedType>(r)->setOwner(constraint.get());

            bool ok = tryDispatchHasIndexer(recursionDepth, constraint, option, indexType, r, seen);
            // If we've cut a recursive loop short, skip it.
            if (!ok)
                continue;

            r = follow(r);
            success = true;
            ub.add(r);
        }

        // We need to distinguish between the empty case (there
        // were no valid indexable types) and the top type (one of the
        // indexable result types was unknown). UnionBuilder will opt to
        // only record that its seen a top type as an optimization. we
        // add a flag to distinguish these cases.
        if (success)
            bind(constraint, resultType, ub.build());
        else
            bind(constraint, resultType, builtinTypes->errorType);

        return true;
    }

    bind(constraint, resultType, builtinTypes->errorType);

    return true;
}

namespace
{

struct BlockedTypeFinder : TypeOnceVisitor
{
    std::optional<TypeId> blocked;

    BlockedTypeFinder()
        : TypeOnceVisitor("ContainsGenerics_DEPRECATED", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty) override
    {
        // If we've already found one, stop traversing.
        return !blocked.has_value();
    }

    bool visit(TypeId ty, const BlockedType&) override
    {
        blocked = ty;
        return false;
    }
};

} // namespace

bool ConstraintSolver::tryDispatch(const HasIndexerConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId subjectType = follow(c.subjectType);
    const TypeId indexType = follow(c.indexType);

    if (isBlocked(subjectType))
        return block(subjectType, constraint);

    if (isBlocked(indexType))
        return block(indexType, constraint);

    BlockedTypeFinder btf;

    btf.visit(subjectType);

    if (btf.blocked)
        return block(*btf.blocked, constraint);
    int recursionDepth = 0;

    DenseHashSet<TypeId> seen;

    auto result = tryDispatchHasIndexer(recursionDepth, constraint, subjectType, indexType, c.resultType, seen);

    // CLI-205496: This implies that we also need an edge representing
    // having an indexer, which is terrifying.
    if (result)
        unblock(subjectType, Location{});

    return result;
}

bool ConstraintSolver::tryDispatch(const AssignPropConstraint& c, NotNull<const Constraint> constraint)
{
    TypeId lhsType = follow(c.lhsType);
    const std::string& propName = c.propName;
    const TypeId rhsType = follow(c.rhsType);

    if (isBlocked(lhsType))
        return block(lhsType, constraint);

    // 1. lhsType is a class that already has the prop
    // 2. lhsType is a table that already has the prop (or a union or
    //    intersection that has the prop in aggregate)
    // 3. lhsType has a metatable that already has the prop
    // 4. lhsType is an unsealed table that does not have the prop, but has a
    //    string indexer
    // 5. lhsType is an unsealed table that does not have the prop or a string
    //    indexer

    // Important: In every codepath through this function, the type `c.propType`
    // must be bound to something, even if it's just the errorType.

    if (auto lhsExternType = get<ExternType>(lhsType))
    {
        if (FFlag::DebugLuauUserDefinedClasses && c.privateField)
        {
            // lhsType could be an extern type which needs to index with brackets
            if (!lhsExternType->relation)
            {
                bind(constraint, c.propType, builtinTypes->anyType);
                return true;
            }

            if (const TypeId* propType = lhsExternType->privateProps.find(propName))
            {
                bind(constraint, c.propType, *propType);
                unify(constraint, rhsType, c.propType);
                return true;
            }
            else
            {
                bind(constraint, c.propType, builtinTypes->anyType);
                return true;
            }
        }

        const Property* prop = lookupExternTypeProp(lhsExternType, propName);
        if (!prop || !prop->writeTy.has_value())
        {
            bind(constraint, c.propType, builtinTypes->anyType);
            return true;
        }

        bind(constraint, c.propType, *prop->writeTy);
        unify(constraint, rhsType, *prop->writeTy);
        return true;
    }

    if (FFlag::DebugLuauUserDefinedClasses && c.privateField)
    {
        bind(constraint, c.propType, builtinTypes->anyType);
        unify(constraint, lhsType, builtinTypes->objectType);
        return true;
    }

    if (auto lhsFree = getMutable<FreeType>(lhsType))
    {

        auto lhsFreeUpperBound = follow(lhsFree->upperBound);

        const auto [blocked, maybeTy, isIndex] =
            FFlag::LuauNonreentrantLookupTableProp
                ? lookupTableProp(constraint, lhsType, propName, ValueContext::LValue, /* inConditional */ false, /* suppressSimplification */ false)
                : lookupTableProp_DEPRECATED(constraint, lhsType, propName, ValueContext::LValue);

        if (!blocked.empty())
        {
            for (TypeId t : blocked)
                block(t, constraint);
            return false;
        }
        else if (maybeTy)
        {
            bind(constraint, c.propType, isIndex ? arena->addType(UnionType{{*maybeTy, builtinTypes->nilType}}) : *maybeTy);
            unify(constraint, rhsType, *maybeTy);
            return true;
        }
        else
        {
            TypeId newUpperBound = arena->addType(TableType{TableState::Free, TypeLevel{}, constraint->scope});

            trackInteriorFreeType(constraint->scope, newUpperBound);

            TableType* upperTable = getMutable<TableType>(newUpperBound);
            LUAU_ASSERT(upperTable);

            upperTable->props[c.propName] = rhsType;

            // Food for thought: Could we block if simplification encounters a blocked type?
            lhsFree->upperBound = simplifyIntersection(constraint->scope, constraint->location, lhsFreeUpperBound, newUpperBound);

            bind(constraint, c.propType, rhsType);
            return true;
        }
    }

    // Handle the case that lhsType is a table that already has the property or
    // a matching indexer. This also handles unions and intersections.
    const auto [blocked, maybeTy, isIndex] =
        FFlag::LuauNonreentrantLookupTableProp
            ? lookupTableProp(constraint, lhsType, propName, ValueContext::LValue, /* inConditional */ false, /* suppressSimplification */ false)
            : lookupTableProp_DEPRECATED(constraint, lhsType, propName, ValueContext::LValue);

    if (!blocked.empty())
    {
        for (TypeId t : blocked)
            block(t, constraint);
        return false;
    }

    if (maybeTy)
    {
        TypeId propTy = *maybeTy;
        bind(constraint, c.propType, isIndex ? arena->addType(UnionType{{propTy, builtinTypes->nilType}}) : propTy);
        unify(constraint, rhsType, propTy);
        return true;
    }

    if (auto lhsMeta = get<MetatableType>(lhsType))
        lhsType = follow(lhsMeta->table);

    // Handle the case where the lhs type is a table that does not have the
    // named property. It could be a table with a string indexer, or an unsealed
    // or free table that can grow.
    if (auto lhsTable = getMutable<TableType>(lhsType))
    {
        if (auto it = lhsTable->props.find(propName); it != lhsTable->props.end())
        {
            Property& prop = it->second;

            if (prop.writeTy.has_value())
            {
                bind(constraint, c.propType, *prop.writeTy);
                unify(constraint, rhsType, *prop.writeTy);
                return true;
            }
            else
            {
                LUAU_ASSERT(prop.isReadOnly());
                if (lhsTable->state == TableState::Unsealed || lhsTable->state == TableState::Free)
                {
                    prop.writeTy = prop.readTy;
                    bind(constraint, c.propType, *prop.writeTy);
                    unify(constraint, rhsType, *prop.writeTy);
                    return true;
                }
                else
                {
                    bind(constraint, c.propType, builtinTypes->errorType);
                    return true;
                }
            }
        }

        if (lhsTable->indexer && maybeString(lhsTable->indexer->indexType))
        {
            bind(constraint, c.propType, rhsType);
            unify(constraint, rhsType, lhsTable->indexer->indexResultType);
            return true;
        }

        if (lhsTable->state == TableState::Unsealed || lhsTable->state == TableState::Free)
        {
            // eg if inserting a free type 'a into a table {| |}, anything that
            // might affect {| |} is now known to potentially affect 'a
            cgraph->copyDependenciesOf(lhsType, rhsType);
            bind(constraint, c.propType, rhsType);
            Property& newProp = lhsTable->props[propName];
            newProp.readTy = rhsType;
            newProp.writeTy = rhsType;
            newProp.location = c.propLocation;

            if (lhsTable->state == TableState::Unsealed && c.decrementPropCount)
            {
                LUAU_ASSERT(lhsTable->remainingProps > 0);
                lhsTable->remainingProps -= 1;

                // For some code like:
                //
                //  local T = {}
                //  function T:foo()
                //         return T:bar(5)
                //  end
                //  function T:bar(i)
                //        return i
                //  end
                //
                // We need to wake up an unsealed table if it previously
                // was blocked on missing a member. In the above, we may
                // try to solve for `hasProp T "bar"`, block, then never
                // wake up without forcing a constraint.
                unblock(lhsType, constraint->location);
            }

            return true;
        }
    }

    bind(constraint, c.propType, builtinTypes->errorType);

    return true;
}

bool ConstraintSolver::tryDispatch(const AssignIndexConstraint& c, NotNull<const Constraint> constraint)
{
    const TypeId lhsType = follow(c.lhsType);
    const TypeId indexType = follow(c.indexType);
    const TypeId rhsType = follow(c.rhsType);

    if (isBlocked(lhsType))
        return block(lhsType, constraint);

    // 0. lhsType could be an intersection or union.
    // 1. lhsType is a class with an indexer
    // 2. lhsType is a table with an indexer, or it has a metatable that has an indexer
    // 3. lhsType is a free or unsealed table and can grow an indexer

    // Important: In every codepath through this function, the type `c.propType`
    // must be bound to something, even if it's just the errorType.

    auto tableStuff = [&](TableType* lhsTable) -> std::optional<bool>
    {
        if (lhsTable->indexer)
        {
            unify(constraint, indexType, lhsTable->indexer->indexType);
            unify(constraint, rhsType, lhsTable->indexer->indexResultType);
            bind(constraint, c.propType, addUnion(arena, builtinTypes, {lhsTable->indexer->indexResultType, builtinTypes->nilType}));
            return true;
        }

        if (lhsTable->state == TableState::Unsealed || lhsTable->state == TableState::Free)
        {
            lhsTable->indexer = TableIndexer{indexType, rhsType};
            bind(constraint, c.propType, rhsType);
            return true;
        }

        return {};
    };

    if (auto lhsFree = getMutable<FreeType>(lhsType))
    {
        if (auto lhsTable = getMutable<TableType>(follow(lhsFree->upperBound)))
        {
            if (auto res = tableStuff(lhsTable))
                return *res;
        }

        TypeId newUpperBound =
            arena->addType(TableType{/*props*/ {}, TableIndexer{indexType, rhsType}, TypeLevel{}, constraint->scope, TableState::Free});
        const TableType* newTable = get<TableType>(newUpperBound);
        LUAU_ASSERT(newTable);

        unify(constraint, lhsType, newUpperBound);

        LUAU_ASSERT(newTable->indexer);
        bind(constraint, c.propType, newTable->indexer->indexResultType);
        return true;
    }

    if (auto lhsTable = getMutable<TableType>(lhsType))
    {
        std::optional<bool> res = tableStuff(lhsTable);
        if (res.has_value())
            return *res;
    }

    if (auto lhsExternType = get<ExternType>(lhsType))
    {
        while (true)
        {
            if (lhsExternType->indexer)
            {
                unify(constraint, indexType, lhsExternType->indexer->indexType);
                unify(constraint, rhsType, lhsExternType->indexer->indexResultType);
                bind(constraint, c.propType, arena->addType(UnionType{{lhsExternType->indexer->indexResultType, builtinTypes->nilType}}));
                return true;
            }

            if (lhsExternType->parent)
                lhsExternType = get<ExternType>(lhsExternType->parent);
            else
                break;
        }
        return true;
    }

    if (auto lhsIntersection = getMutable<IntersectionType>(lhsType))
    {
        TypeIds parts;

        for (TypeId t : lhsIntersection)
        {
            if (auto tbl = getMutable<TableType>(follow(t)))
            {
                if (tbl->indexer)
                {
                    unify(constraint, indexType, tbl->indexer->indexType);
                    parts.insert(tbl->indexer->indexResultType);
                }

                if (tbl->state == TableState::Unsealed || tbl->state == TableState::Free)
                {
                    tbl->indexer = TableIndexer{indexType, rhsType};
                    parts.insert(rhsType);
                }
            }
            else if (auto cls = get<ExternType>(follow(t)))
            {
                while (true)
                {
                    if (cls->indexer)
                    {
                        unify(constraint, indexType, cls->indexer->indexType);
                        parts.insert(cls->indexer->indexResultType);
                        break;
                    }

                    if (cls->parent)
                        cls = get<ExternType>(cls->parent);
                    else
                        break;
                }
            }
        }

        TypeId res = simplifyIntersection(constraint->scope, constraint->location, std::move(parts));

        unify(constraint, rhsType, res);
    }

    if (FFlag::LuauAssignIndexHandlesUnions)
    {
        if (const UnionType* lhsUnion = get<UnionType>(lhsType))
        {
            TypeIds indexParts, indexResultParts;
            for (TypeId t : lhsUnion)
            {
                t = follow(t);
                if (const TableType* tbl = get<TableType>(t))
                {
                    if (tbl->indexer)
                    {
                        indexParts.insert(tbl->indexer->indexType);
                        indexResultParts.insert(tbl->indexer->indexResultType);
                    }
                }
                else if (const ExternType* ex = get<ExternType>(t))
                {
                    for (; ex != nullptr; ex = get<ExternType>(ex->parent))
                    {
                        if (ex->indexer)
                        {
                            indexParts.insert(ex->indexer->indexType);
                            indexResultParts.insert(ex->indexer->indexResultType);
                            break;
                        }
                    }
                }
            }

            TypeId index = simplifyIntersection(constraint->scope, constraint->location, std::move(indexParts));
            unify(constraint, indexType, index);

            TypeId indexResult = simplifyIntersection(constraint->scope, constraint->location, std::move(indexResultParts));
            unify(constraint, rhsType, indexResult);
            bind(constraint, c.propType, indexResult);

            return true;
        }
    }

    // Other types do not support index assignment.
    bind(constraint, c.propType, builtinTypes->errorType);

    return true;
}

bool ConstraintSolver::tryDispatch(const UnpackConstraint& c, NotNull<const Constraint> constraint)
{
    TypePackId sourcePack = follow(c.sourcePack);

    if (isBlocked(sourcePack))
        return block(sourcePack, constraint);

    TypePack srcPack = extendTypePack(*arena, builtinTypes, sourcePack, c.resultPack.size());

    auto resultIter = begin(c.resultPack);
    auto resultEnd = end(c.resultPack);

    size_t i = 0;
    while (resultIter != resultEnd)
    {
        if (i >= srcPack.head.size())
            break;

        TypeId srcTy = follow(srcPack.head[i]);
        TypeId resultTy = follow(*resultIter);

        if (get<BlockedType>(resultTy))
        {
            LUAU_ASSERT(canMutate(resultTy, constraint));
            if (follow(srcTy) == resultTy)
            {
                // It is sometimes the case that we find that a blocked type
                // is only blocked on itself. This doesn't actually
                // constitute any meaningful constraint, so we replace it
                // with a free type.
                TypeId f = freshType(arena, builtinTypes, constraint->scope, Polarity::Positive); // FIXME?  Is this the right polarity?
                trackInteriorFreeType(constraint->scope, f);
                bind(constraint, resultTy, f);
            }
            else
                bind(constraint, resultTy, srcTy);
        }
        else
            unify(constraint, srcTy, resultTy);

        ++resultIter;
        ++i;
    }

    // We know that resultPack does not have a tail, but we don't know if
    // sourcePack is long enough to fill every value.  Replace every remaining
    // result TypeId with `nil`.

    while (resultIter != resultEnd)
    {
        TypeId resultTy = follow(*resultIter);
        LUAU_ASSERT(canMutate(resultTy, constraint));
        if (get<BlockedType>(resultTy) || get<PendingExpansionType>(resultTy))
        {
            bind(constraint, resultTy, builtinTypes->nilType);
        }

        ++resultIter;
    }

    return true;
}

bool ConstraintSolver::tryDispatch(const ReduceConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId ty = follow(c.ty);
    TypeFunctionContext context{NotNull{this}, constraint->scope, constraint, subtyping};
    FunctionGraphReductionResult result = reduceTypeFunctions(ty, constraint->location, NotNull{&context}, force);

    for (TypeId r : result.reducedTypes)
        unblock(r, constraint->location);

    for (TypePackId r : result.reducedPacks)
        unblock(r, constraint->location);

    for (TypeId ity : result.irreducibleTypes)
    {
        uninhabitedTypeFunctions.insert(ity);
        unblock(ity, constraint->location);
    }

    bool reductionFinished = result.blockedTypes.empty() && result.blockedPacks.empty();

    ty = follow(ty);

    // If we couldn't reduce this type function, stick it in the set!
    if (get<TypeFunctionInstanceType>(ty) && !result.irreducibleTypes.find(ty))
        typeFunctionsToFinalize[ty] = constraint;

    if (force || reductionFinished)
    {
        for (auto& message : result.messages)
        {
            if (FFlag::LuauCyclicRequireTypeInference)
                reportError(std::move(message.data), message.location, *constraint->moduleName);
            else
                DEPRECATED_reportError(std::move(message));
        }

        // if we're completely dispatching this constraint, we want to record any uninhabited type functions to unblock.
        for (auto error : result.errors)
        {
            if (auto utf = get<UninhabitedTypeFunction>(error))
                uninhabitedTypeFunctions.insert(utf->ty);
            else if (auto utpf = get<UninhabitedTypePackFunction>(error))
                uninhabitedTypeFunctions.insert(utpf->tp);
        }
    }

    if (force)
        return true;

    for (TypeId b : result.blockedTypes)
        block(b, constraint);

    for (TypePackId b : result.blockedPacks)
        block(b, constraint);

    return reductionFinished;
}

bool ConstraintSolver::tryDispatch(const ReducePackConstraint& c, NotNull<const Constraint> constraint)
{
    TypePackId tp = follow(c.tp);

    TypeFunctionContext context{NotNull{this}, constraint->scope, constraint, subtyping};
    FunctionGraphReductionResult result = reduceTypeFunctions(tp, constraint->location, NotNull{&context}, false);

    for (TypeId r : result.reducedTypes)
        unblock(r, constraint->location);

    for (TypePackId r : result.reducedPacks)
        unblock(r, constraint->location);

    bool reductionFinished = result.blockedTypes.empty() && result.blockedPacks.empty();

    if (reductionFinished)
    {
        // if we're completely dispatching this constraint, we want to record any uninhabited type functions to unblock.
        for (auto error : result.errors)
        {
            if (auto utf = get<UninhabitedTypeFunction>(error))
                uninhabitedTypeFunctions.insert(utf->ty);
            else if (auto utpf = get<UninhabitedTypePackFunction>(error))
                uninhabitedTypeFunctions.insert(utpf->tp);
        }
    }

    for (TypeId b : result.blockedTypes)
        block(b, constraint);

    for (TypePackId b : result.blockedPacks)
        block(b, constraint);

    return reductionFinished;
}

bool ConstraintSolver::tryDispatch(const EqualityConstraint& c, NotNull<const Constraint> constraint)
{
    if (FFlag::LuauEqualityConstraintBinds)
    {
        // TODO CLI-234809: This is fairly conservative as it only fires when
        // one free type is unbound. Consider something like:
        //
        //  ('a <: number | string) ~ ('b <: string | boolean)
        //
        // ... in this case, we could consider a new free type 'c that has the
        // upper bound `(number | string) & (string | boolean)` => `string`.
        // Additionally, we could perform this check in the Unifier itself, so
        // that this can be observed as, say, a result of two subtype constraints
        // and not a single equality constraint.
        auto hasNoBounds = [](const FreeType* ft) {
            return is<NeverType>(follow(ft->lowerBound)) && is<UnknownType>(follow(ft->upperBound));
        };

        auto resultType = follow(c.resultType);
        auto assignmentType = follow(c.assignmentType);

        if (auto ft = get<FreeType>(resultType); ft && hasNoBounds(ft))
        {
            bind(constraint, resultType, assignmentType);
            return true;
        }

        if (auto ft = get<FreeType>(assignmentType); ft && hasNoBounds(ft))
        {
            bind(constraint, assignmentType, resultType);
            return true;
        }

        unify(constraint, resultType, assignmentType);
        unify(constraint, assignmentType, resultType);
        return true;
    }
    else
    {
        unify(constraint, c.resultType, c.assignmentType);
        unify(constraint, c.assignmentType, c.resultType);
        return true;
    }
}

struct FindAllUnionMembers : TypeOnceVisitor
{
    TypeIds recordedTys;
    TypeIds blockedTys;

    FindAllUnionMembers()
        : TypeOnceVisitor("FindAllUnionMembers", /* skipBoundTypes */ true)
    {
    }

    bool visit(TypeId ty) override
    {
        recordedTys.insert(ty);
        return false;
    }

    bool visit(TypeId ty, const BlockedType&) override
    {
        blockedTys.insert(ty);
        return false;
    }
    bool visit(TypeId ty, const PendingExpansionType&) override
    {
        blockedTys.insert(ty);
        return false;
    }
    bool visit(TypeId ty, const FreeType&) override
    {
        blockedTys.insert(ty);
        return false;
    }
    bool visit(TypeId ty, const TypeFunctionInstanceType&) override
    {
        blockedTys.insert(ty);
        return false;
    }

    bool visit(TypeId, const UnionType&) override
    {
        return true;
    }

    bool visit(TypeId ty, const TableType& tbl) override
    {
        if (tbl.state != TableState::Sealed)
            blockedTys.insert(ty);
        else
            recordedTys.insert(ty);
        return false;
    }
};

bool ConstraintSolver::tryDispatch(const SimplifyConstraint& c, NotNull<const Constraint> constraint, bool force)
{
    TypeId target = follow(c.ty);

    if (target->persistent || target->owningArena != arena || !is<UnionType>(target))
    {
        // If our target ends up being:
        // - A persistent union like `false?`
        // - A union from another arena
        // - Something other than a union type
        // Then it's either harmful or useless to fire this constraint, so we exit early.
        return true;
    }

    FindAllUnionMembers finder;
    finder.traverse(target);
    if (!finder.blockedTys.empty() && !force)
    {
        for (TypeId ty : finder.blockedTys)
            block(ty, constraint);
        return false;
    }
    TypeId result = builtinTypes->neverType;
    for (TypeId ty : finder.recordedTys)
    {
        ty = follow(ty);
        if (ty == target)
            continue;
        result = simplifyUnion(constraint->scope, constraint->location, result, ty);
    }
    // If we forced, then there _may_ be blocked types, and we should
    // include those in the union as well.
    for (TypeId ty : finder.blockedTys)
    {
        ty = follow(ty);
        if (ty == target)
            continue;
        result = simplifyUnion(constraint->scope, constraint->location, result, ty);
    }
    emplaceType<BoundType>(asMutable(target), result);
    // HACK: This is one of the few spots in the constraint solver where
    // we emplace a type that we do not claim we can mutate. Probably means
    // this code is smelly and should be reworked.
    cgraph->shiftReferences(target, result);
    return true;
}

bool ConstraintSolver::tryDispatch(const PushFunctionTypeConstraint& c, NotNull<const Constraint> constraint)
{
    // NOTE: This logic could probably be combined with that of
    // `FunctionCheckConstraint`, but that constraint currently does a few
    // different things.

    auto expectedFn = get<FunctionType>(follow(c.expectedFunctionType));
    auto fn = get<FunctionType>(follow(c.functionType));

    // If either the expected type or given type aren't functions, then bail.
    if (!expectedFn || !fn)
        return true;

    if (auto instantiated = instantiate(builtinTypes, arena, NotNull{&limits}, constraint->scope, c.expectedFunctionType))
    {
        expectedFn = get<FunctionType>(*instantiated);
        // If we had a function type before, we better have a function type after.
        LUAU_ASSERT(expectedFn);
    }
    else
    {
        // If instantiate fails, just bail.
        return true;
    }

    auto expectedParams = begin(expectedFn->argTypes);
    auto params = begin(fn->argTypes);

    if (expectedParams == end(expectedFn->argTypes) || params == end(fn->argTypes))
        return true;

    if (c.isSelf)
    {
        if (is<FreeType>(follow(*params)))
        {
            bind(constraint, *params, *expectedParams);
        }
        expectedParams++;
        params++;
    }

    // `idx` is an index into the arguments of the attached `AstExprFunction`,
    // we don't need to increment it with respect to arguments in case of a
    // `self` type.
    size_t idx = 0;
    while (idx < c.expr->args.size && expectedParams != end(expectedFn->argTypes) && params != end(fn->argTypes))
    {
        // Annotations should be respected above all else, if we see one bail.
        // A non-free-type is unexpected, so also bail.
        if (!c.expr->args.data[idx]->annotation && get<FreeType>(*params))
            bind(constraint, *params, *expectedParams);

        expectedParams++;
        params++;
        idx++;
    }

    if (!c.expr->returnAnnotation && get<FreeTypePack>(fn->retTypes))
        bind(constraint, fn->retTypes, expectedFn->retTypes);

    return true;
}

bool ConstraintSolver::tryDispatch(const TypeInstantiationConstraint& c, NotNull<const Constraint> constraint)
{
    if (isBlocked(c.functionType))
        return block(c.functionType, constraint);

    bind(
        constraint,
        c.placeholderType,
        instantiateFunctionType(c.functionType, c.typeArguments, c.typePackArguments, constraint->scope, constraint->location)
    );

    return true;
}

template<typename T, typename Predicate>
void dropWhile(std::vector<T>& vec, Predicate pred)
{
    auto it = std::find_if(
        vec.begin(),
        vec.end(),
        [&pred](const T& elem)
        {
            return !pred(elem);
        }
    );
    vec.erase(vec.begin(), it);
}

TypeId ConstraintSolver::instantiateFunctionType(
    TypeId functionTypeId,
    const std::vector<TypeId>& typeArguments,
    const std::vector<TypePackId>& typePackArguments,
    NotNull<Scope> scope,
    const Location& location
)
{
    functionTypeId = follow(functionTypeId);

    // no work to be done if we're not instantiating with anything
    if (typeArguments.empty() && typePackArguments.empty())
        return functionTypeId;

    const FunctionType* ft = get<FunctionType>(functionTypeId);
    if (!ft)
    {
        return functionTypeId;
    }

    DenseHashMap<TypeId, TypeId> replacements;
    auto typeParametersIter = ft->generics.begin();

    for (const TypeId typeArgument : typeArguments)
    {
        if (typeParametersIter == ft->generics.end())
        {
            break;
        }

        replacements[*typeParametersIter++] = typeArgument;
    }

    while (typeParametersIter != ft->generics.end())
    {
        replacements[*typeParametersIter++] = freshType(arena, builtinTypes, scope, Polarity::Mixed);
    }

    DenseHashMap<TypePackId, TypePackId> replacementPacks;
    auto typePackParametersIter = ft->genericPacks.begin();

    for (const TypePackId typePackArgument : typePackArguments)
    {
        if (typePackParametersIter == ft->genericPacks.end())
        {
            break;
        }

        replacementPacks[*typePackParametersIter++] = typePackArgument;
    }

    Replacer r{arena, NotNull{&replacements}, NotNull{&replacementPacks}};

    CloneState cs{builtinTypes};
    // We clone persistent types here to enable instantiation for generic
    // builtins like `table.find`; otherwise, the lines after would
    // immediately corrupt the definitions of the original function.
    auto clonedFunctionTypeId = shallowClone(functionTypeId, *arena, cs, /* clonePersistentTypes */ true);
    FunctionType* ft2 = getMutable<FunctionType>(clonedFunctionTypeId);
    LUAU_ASSERT(ft != ft2);

    // We instantiate all generics, replacing any with free types.
    ft2->generics.clear();

    // However, we only instantiate as many type pack arguments as are given.
    if (!ft2->genericPacks.empty() && typePackArguments.size() < ft2->genericPacks.size())
        ft2->genericPacks.erase(ft2->genericPacks.begin(), ft2->genericPacks.begin() + typePackArguments.size());
    else
        ft2->genericPacks.clear();

    auto result = r.substitute(clonedFunctionTypeId);
    if (!result)
        return builtinTypes->errorType;
    return *result;
}

bool ConstraintSolver::tryDispatch(const PushTypeConstraint& c, NotNull<const Constraint> constraint)
{
    Unifier2 u2{arena, builtinTypes, constraint->scope, NotNull{&iceReporter}, &uninhabitedTypeFunctions};

    // NOTE: If we don't do this check up front, we almost immediately start
    // spawning tons of push type constraints. It's pretty important.
    if (isBlocked(c.expectedType))
    {
        block(c.expectedType, constraint);
        return false;
    }

    DenseHashSet<const void*> empty;
    PushTypeResult result = pushTypeInto(
        c.astTypes, c.astExpectedTypes, NotNull{this}, NotNull{constraint}, NotNull{&empty}, NotNull{&u2}, subtyping, c.expectedType, c.expr
    );

    if (result.incompleteTypes.empty())
        return true;

    for (auto [newExpectedTy, newTargetTy, newExpr] : result.incompleteTypes)
    {
        NotNull<Constraint> addition = FFlag::LuauCyclicRequireTypeInference
                                           ? pushConstraint(
                                                 constraint->scope,
                                                 constraint->location,
                                                 PushTypeConstraint{newExpectedTy, newTargetTy, c.astTypes, c.astExpectedTypes, NotNull{newExpr}},
                                                 constraint->moduleName
                                             )
                                           : DEPRECATED_pushConstraint(
                                                 constraint->scope,
                                                 constraint->location,
                                                 PushTypeConstraint{newExpectedTy, newTargetTy, c.astTypes, c.astExpectedTypes, NotNull{newExpr}}
                                             );
        inheritBlocks(constraint, addition);
    }

    return true;
}

bool ConstraintSolver::tryDispatchIterableTable(TypeId iteratorTy, const IterableConstraint& c, NotNull<const Constraint> constraint)
{
    iteratorTy = follow(iteratorTy);

    if (get<FreeType>(iteratorTy))
    {
        TypeId keyTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        TypeId valueTy = freshType(arena, builtinTypes, constraint->scope, Polarity::Mixed);
        trackInteriorFreeType(constraint->scope, keyTy);
        trackInteriorFreeType(constraint->scope, valueTy);
        TypeId tableTy = arena->addType(TableType{TableState::Sealed, {}, constraint->scope});
        getMutable<TableType>(tableTy)->indexer = TableIndexer{keyTy, valueTy};

        if (FFlag::LuauCyclicRequireTypeInference)
            pushConstraint(constraint->scope, constraint->location, SubtypeConstraint{iteratorTy, tableTy}, constraint->moduleName);
        else
            DEPRECATED_pushConstraint(constraint->scope, constraint->location, SubtypeConstraint{iteratorTy, tableTy});

        auto it = begin(c.variables);
        auto endIt = end(c.variables);
        if (it != endIt)
        {
            bind(constraint, *it, keyTy);
            ++it;
        }
        if (it != endIt)
            bind(constraint, *it, valueTy);

        return true;
    }

    auto unpack = [&](TypeId ty)
    {
        for (TypeId varTy : c.variables)
        {
            LUAU_ASSERT(get<BlockedType>(varTy));
            LUAU_ASSERT(varTy != ty);
            bind(constraint, varTy, ty);
        }
    };

    if (get<AnyType>(iteratorTy))
    {
        unpack(builtinTypes->anyType);
        return true;
    }

    if (get<ErrorType>(iteratorTy))
    {
        unpack(builtinTypes->errorType);
        return true;
    }

    if (get<NeverType>(iteratorTy))
    {
        unpack(builtinTypes->neverType);
        return true;
    }

    // Irksome: I don't think we have any way to guarantee that this table
    // type never has a metatable.

    if (auto iteratorTable = get<TableType>(iteratorTy))
    {
        /*
         * We try not to dispatch IterableConstraints over free tables because
         * it's possible that there are other constraints on the table that will
         * clarify what we should do.
         *
         * We should eventually introduce a type function to talk about iteration.
         */
        if (iteratorTable->state == TableState::Free)
            return block(iteratorTy, constraint);

        if (iteratorTable->indexer)
        {
            std::vector<TypeId> expectedVariables;
            // Add an intersection ReduceConstraint for the indexer result type to denote it can't be nil
            const TypeId intersectionWithNotNil =
                arena->addTypeFunction(builtinTypes->typeFunctions->refineFunc, {iteratorTable->indexer->indexResultType, builtinTypes->notNilType});

            if (FFlag::LuauCyclicRequireTypeInference)
                pushConstraint(constraint->scope, constraint->location, ReduceConstraint{intersectionWithNotNil}, constraint->moduleName);
            else
                DEPRECATED_pushConstraint(constraint->scope, constraint->location, ReduceConstraint{intersectionWithNotNil});

            expectedVariables = {iteratorTable->indexer->indexType, intersectionWithNotNil};

            while (c.variables.size() >= expectedVariables.size())
                expectedVariables.push_back(builtinTypes->errorType);

            for (size_t i = 0; i < c.variables.size(); ++i)
            {
                LUAU_ASSERT(c.variables[i] != expectedVariables[i]);

                unify(constraint, c.variables[i], expectedVariables[i]);

                bind(constraint, c.variables[i], expectedVariables[i]);
            }
        }
        else
            unpack(builtinTypes->errorType);
    }
    else if (std::optional<TypeId> iterFn = findMetatableEntry(builtinTypes, errors, iteratorTy, "__iter", Location{}))
    {
        if (isBlocked(*iterFn))
        {
            return block(*iterFn, constraint);
        }

        if (std::optional<TypeId> instantiatedIterFn = instantiate(builtinTypes, arena, NotNull{&limits}, constraint->scope, *iterFn))
        {
            if (auto iterFtv = get<FunctionType>(*instantiatedIterFn))
            {
                TypePackId expectedIterArgs = arena->addTypePack({iteratorTy});
                unify(constraint, iterFtv->argTypes, expectedIterArgs);

                TypePack iterRets = extendTypePack(*arena, builtinTypes, iterFtv->retTypes, 2);

                if (iterRets.head.size() < 1)
                {
                    // We've done what we can; this will get reported as an
                    // error by the type checker.
                    return true;
                }

                TypeId nextFn = iterRets.head[0];

                if (std::optional<TypeId> instantiatedNextFn = instantiate(builtinTypes, arena, NotNull{&limits}, constraint->scope, nextFn))
                {
                    const FunctionType* nextFn = get<FunctionType>(*instantiatedNextFn);

                    // If nextFn is nullptr, then the iterator function has an improper signature.
                    if (nextFn)
                        unpackAndAssign(c.variables, nextFn->retTypes, constraint);

                    return true;
                }
                else
                {
                    if (FFlag::LuauCyclicRequireTypeInference)
                        reportError(UnificationTooComplex{}, constraint->location, *constraint->moduleName);
                    else
                        DEPRECATED_reportError(UnificationTooComplex{}, constraint->location);
                }
            }
            else
            {
                // TODO: Support __call and function overloads (what does an overload even mean for this?)
            }
        }
        else
        {
            if (FFlag::LuauCyclicRequireTypeInference)
                reportError(UnificationTooComplex{}, constraint->location, *constraint->moduleName);
            else
                DEPRECATED_reportError(UnificationTooComplex{}, constraint->location);
        }
    }
    else if (auto iteratorMetatable = get<MetatableType>(iteratorTy))
    {
        // If the metatable does not contain a `__iter` metamethod, then we iterate over the table part of the metatable.
        // If we encounter a degenerate metatable, where table points to the original type, then don't recurse.
        if (FFlag::LuauIterableMetatableSelfReference && follow(iteratorMetatable->table) == iteratorTy)
        {
            unpack(builtinTypes->errorType);
            return true;
        }

        return tryDispatchIterableTable(iteratorMetatable->table, c, constraint);
    }
    else if (auto primitiveTy = get<PrimitiveType>(iteratorTy); primitiveTy && primitiveTy->type == PrimitiveType::Type::Table)
        unpack(builtinTypes->unknownType);
    else
    {
        unpack(builtinTypes->errorType);
    }

    return true;
}

bool ConstraintSolver::tryDispatchIterableFunction(TypeId nextTy, TypeId tableTy, const IterableConstraint& c, NotNull<const Constraint> constraint)
{
    const FunctionType* nextFn = get<FunctionType>(nextTy);
    // If this does not hold, we should've never called `tryDispatchIterableFunction` in the first place.
    LUAU_ASSERT(nextFn);

    // the type of the `nextAstFragment` is the `nextTy`.
    (*c.astForInNextTypes)[c.nextAstFragment] = nextTy;

    // Construct a FunctionCallConstraint, to help us learn about the type of the loop variables being assigned to in this iterable
    TypePackId tableTyPack = arena->addTypePack({tableTy});

    TypePackId variablesPack = arena->addTypePack(BlockedTypePack{});

    auto callConstraint =
        FFlag::LuauCyclicRequireTypeInference
            ? pushConstraint(
                  constraint->scope, constraint->location, FunctionCallConstraint{nextTy, tableTyPack, variablesPack}, constraint->moduleName
              )
            : DEPRECATED_pushConstraint(constraint->scope, constraint->location, FunctionCallConstraint{nextTy, tableTyPack, variablesPack});

    getMutable<BlockedTypePack>(variablesPack)->owner = callConstraint.get();

    auto unpackConstraint = unpackAndAssign(c.variables, variablesPack, constraint);

    inheritBlocks(constraint, callConstraint);

    inheritBlocks(unpackConstraint, callConstraint);
    return true;
}

NotNull<const Constraint> ConstraintSolver::unpackAndAssign(
    const std::vector<TypeId> destTypes,
    TypePackId srcTypes,
    NotNull<const Constraint> constraint
)
{
    auto c = FFlag::LuauCyclicRequireTypeInference
                 ? pushConstraint(constraint->scope, constraint->location, UnpackConstraint{destTypes, srcTypes}, constraint->moduleName)
                 : DEPRECATED_pushConstraint(constraint->scope, constraint->location, UnpackConstraint{destTypes, srcTypes});

    for (TypeId t : destTypes)
    {
        BlockedType* bt = getMutable<BlockedType>(t);
        LUAU_ASSERT(bt);
        bt->replaceOwner(c);
    }

    return c;
}

TablePropLookupResult ConstraintSolver::lookupTableProp_DEPRECATED(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    const std::string& propName,
    ValueContext context,
    bool inConditional,
    bool suppressSimplification,
    bool privateField
)
{
    LUAU_ASSERT(!FFlag::LuauNonreentrantLookupTableProp);
    LUAU_ASSERT(FFlag::DebugLuauUserDefinedClasses || !privateField);
    DenseHashSet<TypeId> seen;
    return lookupTableProp_DEPRECATED(constraint, subjectType, propName, context, inConditional, suppressSimplification, privateField, seen);
}

TablePropLookupResult ConstraintSolver::lookupTableProp_DEPRECATED(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    const std::string& propName,
    ValueContext context,
    bool inConditional,
    bool suppressSimplification,
    bool privateField,
    DenseHashSet<TypeId>& seen
)
{
    LUAU_ASSERT(!FFlag::LuauNonreentrantLookupTableProp);
    LUAU_ASSERT(FFlag::DebugLuauUserDefinedClasses || !privateField);
    if (seen.contains(subjectType))
        return {};

    ScopedSeenSet<DenseHashSet<TypeId>, TypeId> ss{seen, subjectType};

    subjectType = follow(subjectType);

    if (isBlocked(subjectType))
        return {{subjectType}, std::nullopt};
    else if (get<AnyType>(subjectType) || get<NeverType>(subjectType) || get<ErrorType>(subjectType))
    {
        return {{}, subjectType};
    }
    else if (auto ttv = getMutable<TableType>(subjectType))
    {
        if (FFlag::DebugLuauUserDefinedClasses && privateField)
            return {{}, std::nullopt};

        if (auto prop = ttv->props.find(propName); prop != ttv->props.end())
        {
            switch (context)
            {
            case ValueContext::RValue:
                if (auto rt = prop->second.readTy)
                    return {{}, rt};
                break;
            case ValueContext::LValue:
                if (auto wt = prop->second.writeTy)
                    return {{}, wt};
                break;
            }
        }

        if (ttv->indexer)
        {
            if (isBlocked(ttv->indexer->indexType))
                return {{ttv->indexer->indexType}, std::nullopt, true};

            // CLI-169235: This is silly but this needs to use the same
            // logic as `index<_, _>`
            TypeId fauxLiteral = arena->addType(SingletonType{StringSingleton{propName}});
            if (fastIsSubtype(fauxLiteral, ttv->indexer->indexType))
                return {/* blockedTypes */ {}, ttv->indexer->indexResultType, /* isIndex */ true};
        }

        if (ttv->state == TableState::Free)
        {
            TypeId result = freshType(arena, builtinTypes, ttv->scope, Polarity::Mixed);
            trackInteriorFreeType(ttv->scope, result);
            switch (context)
            {
            case ValueContext::RValue:
                ttv->props[propName].readTy = result;
                break;
            case ValueContext::LValue:
                if (auto it = ttv->props.find(propName); it != ttv->props.end() && it->second.isReadOnly())
                {
                    // We do infer read-only properties, but we do not infer
                    // separate read and write types.
                    //
                    // If we encounter a case where a free table has a read-only
                    // property that we subsequently sense a write to, we make
                    // the judgement that the property is read-write and that
                    // both the read and write types are the same.

                    Property& prop = it->second;

                    prop.writeTy = prop.readTy;
                    return {{}, *prop.readTy};
                }
                else
                    ttv->props[propName] = Property::rw(result);

                break;
            }
            return {{}, result};
        }

        // If we are in a conditional context, we treat the property as present
        // and `unknown` because we may be _refining_ a table to include that
        // property.
        if (inConditional)
            return {{}, builtinTypes->unknownType};
    }
    else if (auto mt = get<MetatableType>(subjectType); mt && context == ValueContext::LValue)
    {
        // TODO __newindex: CLI-199848
        return lookupTableProp_DEPRECATED(constraint, mt->table, propName, context, inConditional, suppressSimplification, privateField, seen);
    }
    else if (auto mt = get<MetatableType>(subjectType); mt && context == ValueContext::RValue)
    {
        auto result = lookupTableProp_DEPRECATED(constraint, mt->table, propName, context, inConditional, suppressSimplification, privateField, seen);
        if (!result.blockedTypes.empty() || result.propType)
            return result;

        TypeId mtt = follow(mt->metatable);

        if (get<BlockedType>(mtt))
            return {{mtt}, std::nullopt};
        else if (auto metatable = get<TableType>(mtt))
        {
            auto indexProp = metatable->props.find("__index");
            if (indexProp == metatable->props.end())
                return {{}, result.propType};

            // TODO: __index can be an overloaded function.

            // if the property is write-only, then surely we cannot read from it.
            if (indexProp->second.isWriteOnly())
                return {{}, builtinTypes->errorType};

            TypeId indexType = follow(*indexProp->second.readTy);

            if (auto ft = get<FunctionType>(indexType))
            {
                TypePack rets = extendTypePack(*arena, builtinTypes, ft->retTypes, 1);
                if (1 == rets.head.size())
                    return {{}, rets.head[0]};
                else
                {
                    // This should probably be an error: We need the first result of the MT.__index method,
                    // but it returns 0 values.  See CLI-68672
                    return {{}, builtinTypes->nilType};
                }
            }
            else
                return lookupTableProp_DEPRECATED(
                    constraint, indexType, propName, context, inConditional, suppressSimplification, privateField, seen
                );
        }
        else if (get<MetatableType>(mtt))
            return lookupTableProp_DEPRECATED(constraint, mtt, propName, context, inConditional, suppressSimplification, privateField, seen);
    }
    else if (auto ct = get<ExternType>(subjectType))
    {
        if (FFlag::DebugLuauUserDefinedClasses && privateField)
        {
            if (const TypeId* propType = lookupPrivateProp(ct, propName))
                return {{}, *propType, false};
            return {{}, std::nullopt};
        }

        if (auto p = lookupExternTypeProp(ct, propName))
            return {{}, context == ValueContext::RValue ? p->readTy : p->writeTy};

        if (FFlag::DebugLuauUserDefinedClasses)
        {
            if (ct->metatable)
            {
                if (const TableType* tt = get<TableType>(*ct->metatable))
                {
                    // For user-defined classes, the instance metatable holds metamethods (e.g. __add)
                    // directly in its props rather than under an __index table.
                    if (auto prop = tt->props.find(propName); prop != tt->props.end())
                        return {{}, context == ValueContext::RValue ? prop->second.readTy : prop->second.writeTy};
                }
            }
        }

        if (ct->indexer)
        {
            return {{}, ct->indexer->indexResultType, /* isIndex = */ true};
        }
    }
    else if (auto pt = get<PrimitiveType>(subjectType); pt && pt->metatable)
    {
        const TableType* metatable = get<TableType>(follow(*pt->metatable));
        LUAU_ASSERT(metatable);

        auto indexProp = metatable->props.find("__index");
        if (indexProp == metatable->props.end())
            return {{}, std::nullopt};

        // if the property is write-only, then surely we cannot read from it.
        if (indexProp->second.isWriteOnly())
            return {{}, builtinTypes->errorType};

        return lookupTableProp_DEPRECATED(
            constraint, *indexProp->second.readTy, propName, context, inConditional, suppressSimplification, privateField, seen
        );
    }
    else if (auto ft = get<FreeType>(subjectType))
    {
        // If we see a private field access, we just bind to the top object type and give up
        if (FFlag::DebugLuauUserDefinedClasses && privateField)
        {
            unify(constraint, subjectType, builtinTypes->objectType);
            return {{}, std::nullopt};
        }

        const TypeId upperBound = follow(ft->upperBound);

        if (get<TableType>(upperBound) || get<PrimitiveType>(upperBound))
        {
            TablePropLookupResult res =
                lookupTableProp_DEPRECATED(constraint, upperBound, propName, context, inConditional, suppressSimplification, privateField, seen);
            // Here, res.propType is empty if res is a sealed table or a primitive that lacks the property.
            // When this happens, we still want to add to the upper bound of the type.
            if (res.propType)
                return res;
        }

        NotNull<Scope> scope{ft->scope};

        const TypeId newUpperBound = arena->addType(TableType{TableState::Free, TypeLevel{}, scope});

        trackInteriorFreeType(constraint->scope, newUpperBound);

        TableType* tt = getMutable<TableType>(newUpperBound);
        LUAU_ASSERT(tt);
        TypeId propType = freshType(arena, builtinTypes, scope, Polarity::Mixed);
        trackInteriorFreeType(scope, propType);

        switch (context)
        {
        case ValueContext::RValue:
            tt->props[propName] = Property::readonly(propType);
            break;
        case ValueContext::LValue:
            tt->props[propName] = Property::rw(propType);
            break;
        }

        unify(constraint, subjectType, newUpperBound);

        return {{}, propType};
    }
    else if (auto utv = get<UnionType>(subjectType))
    {
        std::vector<TypeId> blocked;
        std::set<TypeId> options;

        for (TypeId ty : utv)
        {
            auto result = lookupTableProp_DEPRECATED(constraint, ty, propName, context, inConditional, suppressSimplification, privateField, seen);
            blocked.insert(blocked.end(), result.blockedTypes.begin(), result.blockedTypes.end());
            if (result.propType)
                options.insert(*result.propType);
        }

        if (!blocked.empty())
            return {std::move(blocked), std::nullopt};

        if (options.empty())
            return {{}, std::nullopt};
        else if (options.size() == 1)
            return {{}, *begin(options)};
        else if (options.size() == 2 && !suppressSimplification)
        {
            TypeId one = *begin(options);
            TypeId two = *(++begin(options));

            // if we're in an lvalue context, we need the _common_ type here.
            if (context == ValueContext::LValue)
                return {{}, simplifyIntersection(constraint->scope, constraint->location, one, two)};

            return {{}, simplifyUnion(constraint->scope, constraint->location, one, two)};
        }
        // if we're in an lvalue context, we need the _common_ type here.
        else if (context == ValueContext::LValue)
            return {{}, arena->addType(IntersectionType{std::vector<TypeId>(begin(options), end(options))})};
        else
            return {{}, arena->addType(UnionType{std::vector<TypeId>(begin(options), end(options))})};
    }
    else if (auto itv = get<IntersectionType>(subjectType))
    {
        std::vector<TypeId> blocked;
        std::set<TypeId> options;

        for (TypeId ty : itv)
        {
            auto result = lookupTableProp_DEPRECATED(constraint, ty, propName, context, inConditional, suppressSimplification, privateField, seen);
            blocked.insert(blocked.end(), result.blockedTypes.begin(), result.blockedTypes.end());
            if (result.propType)
                options.insert(*result.propType);
        }

        if (!blocked.empty())
            return {std::move(blocked), std::nullopt};

        if (options.empty())
            return {{}, std::nullopt};
        else if (options.size() == 1)
            return {{}, *begin(options)};
        else if (options.size() == 2 && !suppressSimplification)
        {
            TypeId one = *begin(options);
            TypeId two = *(++begin(options));
            return {{}, simplifyIntersection(constraint->scope, constraint->location, one, two)};
        }
        else
            return {{}, arena->addType(IntersectionType{std::vector<TypeId>(begin(options), end(options))})};
    }
    else if (auto pt = get<PrimitiveType>(subjectType))
    {
        // if we are in a conditional context, we treat the property as present
        // and `unknown` because we may be _refining_ a table to include that
        // property.
        if (inConditional && pt->type == PrimitiveType::Table)
            return {{}, builtinTypes->unknownType};
    }

    return {{}, std::nullopt};
}

TablePropLookupResult ConstraintSolver::lookupTableProp(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    const std::string& propName,
    ValueContext context,
    bool inConditional,
    bool suppressSimplification,
    bool privateField
)
{
    LUAU_ASSERT(FFlag::LuauNonreentrantLookupTableProp);
    LUAU_ASSERT(FFlag::DebugLuauUserDefinedClasses || !privateField);
    DenseHashMap<TypeId, std::optional<std::pair<TypeId, bool>>> cache;
    TypeIds blockedTypes;

    if (auto result = lookupTablePropHelper(
            constraint, subjectType, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
        ))
    {
        return {blockedTypes.take(), result->first, result->second};
    }

    return {blockedTypes.take(), std::nullopt, false};
}


std::optional<std::pair<TypeId, bool>> ConstraintSolver::lookupTablePropHelper(
    NotNull<const Constraint> constraint,
    TypeId subjectType,
    const std::string& propName,
    ValueContext context,
    TypeIds& blockedTypes,
    DenseHashMap<TypeId, std::optional<std::pair<TypeId, bool>>>& cache,
    bool inConditional,
    bool suppressSimplification,
    bool privateField
)
{
    LUAU_ASSERT(FFlag::LuauNonreentrantLookupTableProp);
    LUAU_ASSERT(FFlag::DebugLuauUserDefinedClasses || !privateField);

    subjectType = follow(subjectType);

    if (auto entry = cache.find(subjectType))
        return *entry;

    cache[subjectType] = std::nullopt;

    auto aux = [&]() -> std::optional<std::pair<TypeId, bool>>
    {
        if (isBlocked(subjectType))
        {
            blockedTypes.insert(subjectType);
            return std::nullopt;
        }
        else if (get<AnyType>(subjectType) || get<NeverType>(subjectType) || get<ErrorType>(subjectType))
        {
            return {{subjectType, false}};
        }
        else if (auto ttv = getMutable<TableType>(subjectType))
        {
            if (FFlag::DebugLuauUserDefinedClasses && privateField)
                return std::nullopt;

            if (auto prop = ttv->props.find(propName); prop != ttv->props.end())
            {
                switch (context)
                {
                case ValueContext::RValue:
                    if (auto rt = prop->second.readTy)
                        return {{*rt, false}};
                    break;
                case ValueContext::LValue:
                    if (auto wt = prop->second.writeTy)
                        return {{*wt, false}};
                    break;
                }
            }

            if (ttv->indexer)
            {
                if (isBlocked(ttv->indexer->indexType))
                {
                    blockedTypes.insert(ttv->indexer->indexType);
                    return std::nullopt;
                }

                // CLI-169235: This is silly but this needs to use the same
                // logic as `index<_, _>`
                TypeId fauxLiteral = arena->addType(SingletonType{StringSingleton{propName}});
                if (fastIsSubtype(fauxLiteral, ttv->indexer->indexType))
                    return {{ttv->indexer->indexResultType, true}};
            }

            if (ttv->state == TableState::Free)
            {
                TypeId result = freshType(arena, builtinTypes, ttv->scope, Polarity::Mixed);
                trackInteriorFreeType(ttv->scope, result);
                switch (context)
                {
                case ValueContext::RValue:
                    ttv->props[propName].readTy = result;
                    break;
                case ValueContext::LValue:
                    if (auto it = ttv->props.find(propName); it != ttv->props.end() && it->second.isReadOnly())
                    {
                        // We do infer read-only properties, but we do not infer
                        // separate read and write types.
                        //
                        // If we encounter a case where a free table has a read-only
                        // property that we subsequently sense a write to, we make
                        // the judgement that the property is read-write and that
                        // both the read and write types are the same.

                        Property& prop = it->second;

                        prop.writeTy = prop.readTy;
                        return {{*prop.readTy, false}};
                    }
                    else
                        ttv->props[propName] = Property::rw(result);

                    break;
                }
                return {{result, false}};
            }

            // If we are in a conditional context, we treat the property as present
            // and `unknown` because we may be _refining_ a table to include that
            // property.
            if (inConditional)
                return {{builtinTypes->unknownType, false}};
        }
        else if (auto mt = get<MetatableType>(subjectType); mt && context == ValueContext::LValue)
        {
            // TODO __newindex: CLI-199848
            return lookupTablePropHelper(
                constraint, mt->table, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
            );
        }
        else if (auto mt = get<MetatableType>(subjectType); mt && context == ValueContext::RValue)
        {
            auto result = lookupTablePropHelper(
                constraint, mt->table, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
            );
            if (result || !blockedTypes.empty())
                return result;

            TypeId mtt = follow(mt->metatable);

            if (get<BlockedType>(mtt))
            {
                blockedTypes.insert(mtt);
                return {};
            }
            else if (auto metatable = get<TableType>(mtt))
            {
                auto indexProp = metatable->props.find("__index");
                if (indexProp == metatable->props.end())
                    return result;

                // TODO: __index can be an overloaded function.

                // if the property is write-only, then surely we cannot read from it.
                if (indexProp->second.isWriteOnly())
                    return {{builtinTypes->errorType, false}};

                TypeId indexType = follow(*indexProp->second.readTy);

                if (auto ft = get<FunctionType>(indexType))
                {
                    TypePack rets = extendTypePack(*arena, builtinTypes, ft->retTypes, 1);
                    if (1 == rets.head.size())
                        return {{rets.head[0], false}};
                    else
                    {
                        // This should probably be an error: We need the first result of the MT.__index method,
                        // but it returns 0 values.  See CLI-68672
                        return {{builtinTypes->nilType, false}};
                    }
                }
                else
                    return lookupTablePropHelper(
                        constraint, indexType, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
                    );
            }
            else if (get<MetatableType>(mtt))
            {
                return lookupTablePropHelper(
                    constraint, mtt, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
                );
            }
        }
        else if (auto ct = get<ExternType>(subjectType))
        {
            if (FFlag::DebugLuauUserDefinedClasses && privateField)
            {
                if (const TypeId* propType = lookupPrivateProp(ct, propName))
                    return {{*propType, false}};
                return std::nullopt;
            }

            if (auto p = lookupExternTypeProp(ct, propName))
            {
                switch (context)
                {
                case ValueContext::RValue:
                    if (p->readTy)
                        return {{*p->readTy, false}};
                    break;
                case ValueContext::LValue:
                    if (p->writeTy)
                        return {{*p->writeTy, false}};
                    break;
                default:
                    LUAU_UNREACHABLE();
                }
                return std::nullopt;
            }

            if (FFlag::DebugLuauUserDefinedClasses)
            {
                if (ct->metatable)
                {
                    if (const TableType* tt = get<TableType>(*ct->metatable))
                    {
                        // For user-defined classes, the instance metatable holds metamethods (e.g. __add)
                        // directly in its props rather than under an __index table.
                        if (auto prop = tt->props.find(propName); prop != tt->props.end())
                        {
                            switch (context)
                            {
                            case ValueContext::RValue:
                                if (prop->second.readTy)
                                    return {{*prop->second.readTy, false}};
                                break;
                            case ValueContext::LValue:
                                if (prop->second.writeTy)
                                    return {{*prop->second.writeTy, false}};
                                break;
                            default:
                                LUAU_UNREACHABLE();
                            }
                            return std::nullopt;
                        }
                    }
                }
            }

            if (ct->indexer)
                return {{ct->indexer->indexResultType, true}};
        }
        else if (auto pt = get<PrimitiveType>(subjectType); pt && pt->metatable)
        {
            const TableType* metatable = get<TableType>(follow(*pt->metatable));
            LUAU_ASSERT(metatable);

            auto indexProp = metatable->props.find("__index");
            if (indexProp == metatable->props.end())
                return std::nullopt;

            // if the property is write-only, then surely we cannot read from it.
            if (indexProp->second.isWriteOnly())
                return {{builtinTypes->errorType, false}};

            return lookupTablePropHelper(
                constraint, *indexProp->second.readTy, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
            );
        }
        else if (auto ft = get<FreeType>(subjectType))
        {
            // If we see a private field access, we just bind to the top object type and give up
            if (FFlag::DebugLuauUserDefinedClasses && privateField)
            {
                unify(constraint, subjectType, builtinTypes->objectType);
                return std::nullopt;
            }

            const TypeId upperBound = follow(ft->upperBound);

            if (get<TableType>(upperBound) || get<PrimitiveType>(upperBound))
            {
                // Here, res is empty if res is a sealed table or a primitive that lacks the property.
                // When this happens, we still want to add to the upper bound of the type.
                if (auto res = lookupTablePropHelper(
                        constraint, upperBound, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
                    ))
                    return res;
            }

            NotNull<Scope> scope{ft->scope};

            const TypeId newUpperBound = arena->addType(TableType{TableState::Free, TypeLevel{}, scope});

            trackInteriorFreeType(constraint->scope, newUpperBound);

            TableType* tt = getMutable<TableType>(newUpperBound);
            LUAU_ASSERT(tt);
            TypeId propType = freshType(arena, builtinTypes, scope, Polarity::Mixed);
            trackInteriorFreeType(scope, propType);

            switch (context)
            {
            case ValueContext::RValue:
                tt->props[propName] = Property::readonly(propType);
                break;
            case ValueContext::LValue:
                tt->props[propName] = Property::rw(propType);
                break;
            }

            unify(constraint, subjectType, newUpperBound);

            return {{propType, false}};
        }
        else if (auto utv = get<UnionType>(subjectType))
        {
            std::set<TypeId> options;

            if (context == ValueContext::LValue)
            {
                bool isIndex = true;

                for (TypeId ty : utv)
                {
                    if (auto res = lookupTablePropHelper(
                            constraint, ty, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
                        ))
                    {
                        options.insert(res->first);
                        isIndex &= res->second;
                    }
                }


                // If we're in an lvalue context, we need the common type here,
                // so if there are more than one result types then we mint an
                // intersection.

                if (options.empty())
                    return std::nullopt;
                else if (options.size() == 1)
                    return {{*begin(options), isIndex}};
                else if (options.size() == 2 && !suppressSimplification)
                {
                    TypeId one = *begin(options);
                    TypeId two = *(++begin(options));

                    return {{simplifyIntersection(constraint->scope, constraint->location, one, two), isIndex}};
                }
                else
                    return {{arena->addType(IntersectionType{std::vector<TypeId>(begin(options), end(options))}), isIndex}};
            }
            else
            {
                LUAU_ASSERT(context == ValueContext::RValue);
                bool isIndex = false;

                for (TypeId ty : utv)
                {
                    if (auto res = lookupTablePropHelper(
                            constraint, ty, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
                        ))
                    {
                        options.insert(res->first);
                        isIndex |= res->second;
                    }
                }

                if (options.empty())
                    return std::nullopt;
                else if (options.size() == 1)
                    return {{*begin(options), isIndex}};
                else if (options.size() == 2 && !suppressSimplification)
                {
                    TypeId one = *begin(options);
                    TypeId two = *(++begin(options));

                    return {{simplifyUnion(constraint->scope, constraint->location, one, two), isIndex}};
                }
                else
                    return {{arena->addType(UnionType{std::vector<TypeId>(begin(options), end(options))}), isIndex}};
            }
        }
        else if (auto itv = get<IntersectionType>(subjectType))
        {
            std::set<TypeId> options;
            bool isIndex = true;

            for (TypeId ty : itv)
            {
                if (auto res = lookupTablePropHelper(
                        constraint, ty, propName, context, blockedTypes, cache, inConditional, suppressSimplification, privateField
                    ))
                {

                    options.insert(res->first);
                    isIndex &= res->second;
                }
            }

            if (options.empty())
                return std::nullopt;
            else if (options.size() == 1)
                return {{*begin(options), isIndex}};
            else if (options.size() == 2 && !suppressSimplification)
            {
                TypeId one = *begin(options);
                TypeId two = *(++begin(options));
                return {{simplifyIntersection(constraint->scope, constraint->location, one, two), isIndex}};
            }
            else
                return {{arena->addType(IntersectionType{std::vector<TypeId>(begin(options), end(options))}), isIndex}};
        }
        else if (auto pt = get<PrimitiveType>(subjectType))
        {
            // if we are in a conditional context, we treat the property as present
            // and `unknown` because we may be _refining_ a table to include that
            // property.
            if (inConditional && pt->type == PrimitiveType::Table)
                return {{builtinTypes->unknownType, false}};
        }

        return std::nullopt;
    };

    auto result = aux();
    cache[subjectType] = result;
    return result;
}

template<typename TID>
bool ConstraintSolver::unify(NotNull<const Constraint> constraint, TID subTy, TID superTy)
{
    static_assert(std::is_same_v<TID, TypeId> || std::is_same_v<TID, TypePackId>);

    Unifier2 u2{arena, builtinTypes, constraint->scope, NotNull{&iceReporter}, &uninhabitedTypeFunctions};
    auto result = u2.unify(subTy, superTy);

    for (auto&& cv : u2.incompleteSubtypes)
        if (FFlag::LuauCyclicRequireTypeInference)
            inheritBlocks(constraint, pushConstraint(constraint->scope, constraint->location, std::move(cv), constraint->moduleName));
        else
            inheritBlocks(constraint, DEPRECATED_pushConstraint(constraint->scope, constraint->location, std::move(cv)));

    for (const auto& [ty, newUpperBounds] : u2.expandedFreeTypes)
    {
        auto& upperBounds = upperBoundContributors[ty];
        for (auto newUpperBound : newUpperBounds)
            upperBounds.emplace_back(constraint->location, newUpperBound);
    }

    switch (result)
    {
    case UnifyResult::OccursCheckFailed:
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(OccursCheckFailed{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(OccursCheckFailed{}, constraint->location);
        return false;
    case UnifyResult::TooComplex:
        if (FFlag::LuauCyclicRequireTypeInference)
            reportError(UnificationTooComplex{}, constraint->location, *constraint->moduleName);
        else
            DEPRECATED_reportError(UnificationTooComplex{}, constraint->location);
        return false;
    case UnifyResult::Ok:
    default:
        return true;
    }
}

void ConstraintSolver::block(NotNull<const Constraint> target, NotNull<const Constraint> constraint)
{
    const bool newBlock = cgraph->addDependencyOf(target.get(), constraint.get());

    if (newBlock)
    {
        if (logger)
            logger->pushBlock(constraint, target);

        if (FFlag::DebugLuauLogSolver)
            printf("%s depends on constraint %s\n", toString(*constraint, opts).c_str(), toString(*target, opts).c_str());
    }
}

bool ConstraintSolver::block(TypeId target, NotNull<const Constraint> constraint)
{
    const bool newBlock = cgraph->addDependencyOf(follow(target), constraint.get());

    if (newBlock)
    {
        if (logger)
            logger->pushBlock(constraint, target);

        if (FFlag::DebugLuauLogSolver)
            printf("%s depends on TypeId %s\n", toString(*constraint, opts).c_str(), toString(target, opts).c_str());
    }

    return false;
}

bool ConstraintSolver::block(TypePackId target, NotNull<const Constraint> constraint)
{
    const bool newBlock = cgraph->addDependencyOf(follow(target), constraint.get());

    if (newBlock)
    {
        if (logger)
            logger->pushBlock(constraint, target);

        if (FFlag::DebugLuauLogSolver)
            printf("%s depends on TypePackId %s\n", toString(*constraint, opts).c_str(), toString(target, opts).c_str());
    }

    return false;
}

void ConstraintSolver::inheritBlocks(NotNull<const Constraint> source, NotNull<const Constraint> addition)
{
    cgraph->inheritBlocks(source.get(), addition.get());
}

void ConstraintSolver::unblock(TypeId ty, Location location)
{
    DenseHashSet<TypeId> seen;

    TypeId progressed = ty;
    while (true)
    {
        if (seen.find(progressed))
            iceReporter.ice("ConstraintSolver::unblock encountered a self-bound type!", location);
        seen.insert(progressed);

        if (logger)
            logger->popBlock(progressed);

        if (auto bt = get<BoundType>(progressed))
            progressed = bt->boundTo;
        else
            break;
    }

    /**
     * WARNING: It is critical that we pass the unfollowed type here: `unblockTypeOrPack`
     * repairs all of the references from `ty` to its followed type.
     */
    cgraph->unblockTypeOrPack(ty);
}

void ConstraintSolver::unblock(TypePackId progressed, Location)
{
    if (logger)
        logger->popBlock(progressed);

    return cgraph->unblockTypeOrPack(progressed);
}

void ConstraintSolver::reproduceConstraints(
    NotNull<Scope> scope,
    const Location& location,
    const Substitution& subst,
    const std::shared_ptr<ModuleName>& moduleName
)
{
    for (auto [_, newTy] : subst.newTypes)
    {
        if (get<TypeFunctionInstanceType>(newTy))
            pushConstraint(scope, location, ReduceConstraint{newTy}, moduleName);
    }

    for (auto [_, newPack] : subst.newPacks)
    {
        if (get<TypeFunctionInstanceTypePack>(newPack))
            pushConstraint(scope, location, ReducePackConstraint{newPack}, moduleName);
    }
}

void ConstraintSolver::DEPRECATED_reproduceConstraints(NotNull<Scope> scope, const Location& location, const Substitution& subst)
{
    for (auto [_, newTy] : subst.newTypes)
    {
        if (get<TypeFunctionInstanceType>(newTy))
            DEPRECATED_pushConstraint(scope, location, ReduceConstraint{newTy});
    }

    for (auto [_, newPack] : subst.newPacks)
    {
        if (get<TypeFunctionInstanceTypePack>(newPack))
            DEPRECATED_pushConstraint(scope, location, ReducePackConstraint{newPack});
    }
}

bool ConstraintSolver::isBlocked(TypeId ty) const
{
    // FIXME CLI-180636: Eventually this should use the same logic as
    // `SubtypingUnifier`, which is that blocked types are only based
    // on their type and any additional state, rather than looking at
    // `uninhabitedTypeFunctions`.
    ty = follow(ty);

    if (auto tfit = get<TypeFunctionInstanceType>(ty))
    {
        if (tfit->state != TypeFunctionInstanceState::Unsolved)
            return false;
        return uninhabitedTypeFunctions.contains(ty) == false;
    }

    return nullptr != get<BlockedType>(ty) || nullptr != get<PendingExpansionType>(ty);
}

bool ConstraintSolver::isBlocked(TypePackId tp) const
{
    tp = follow(tp);

    if (get<TypeFunctionInstanceTypePack>(tp))
        return uninhabitedTypeFunctions.contains(tp) == false;

    return nullptr != get<BlockedTypePack>(tp);
}

NotNull<Constraint> ConstraintSolver::pushConstraint(
    NotNull<Scope> scope,
    const Location& location,
    ConstraintV cv,
    std::shared_ptr<ModuleName> moduleName
)
{
    LUAU_ASSERT(FFlag::LuauCyclicRequireTypeInference);

    std::optional<SubtypeConstraintRecord> scr;
    if (auto sc = cv.get_if<SubtypeConstraint>())
        scr.emplace(SubtypeConstraintRecord{sc->subType, sc->superType, SubtypingVariance::Covariant});
    else if (auto ec = cv.get_if<EqualityConstraint>())
        scr.emplace(SubtypeConstraintRecord{ec->assignmentType, ec->resultType, SubtypingVariance::Invariant});

    if (scr)
    {
        if (auto f = seenConstraints.find(*scr))
            return NotNull{*f};
    }

    std::unique_ptr<Constraint> c = std::make_unique<Constraint>(scope, location, std::move(cv), std::move(moduleName));
    NotNull<Constraint> borrow = NotNull(c.get());

    if (scr)
        seenConstraints[*scr] = borrow;

    solverConstraints.push_back(std::move(c));
    unsolvedConstraints.emplace_back(borrow);

    if (solverConstraintLimit > 0)
    {
        --solverConstraintLimit;

        if (solverConstraintLimit == 0)
            reportError(CodeTooComplex{}, location, *borrow->moduleName);
    }

    return borrow;
}

NotNull<Constraint> ConstraintSolver::DEPRECATED_pushConstraint(NotNull<Scope> scope, const Location& location, ConstraintV cv)
{
    LUAU_ASSERT(!FFlag::LuauCyclicRequireTypeInference);
    std::optional<SubtypeConstraintRecord> scr;
    if (auto sc = cv.get_if<SubtypeConstraint>())
        scr.emplace(SubtypeConstraintRecord{sc->subType, sc->superType, SubtypingVariance::Covariant});
    else if (auto ec = cv.get_if<EqualityConstraint>())
        scr.emplace(SubtypeConstraintRecord{ec->assignmentType, ec->resultType, SubtypingVariance::Invariant});

    if (scr)
    {
        if (auto f = seenConstraints.find(*scr))
            return NotNull{*f};
    }

    std::unique_ptr<Constraint> c = std::make_unique<Constraint>(scope, location, std::move(cv));
    NotNull<Constraint> borrow = NotNull(c.get());

    if (scr)
        seenConstraints[*scr] = borrow;

    solverConstraints.push_back(std::move(c));
    unsolvedConstraints.emplace_back(borrow);

    if (solverConstraintLimit > 0)
    {
        --solverConstraintLimit;

        if (solverConstraintLimit == 0)
            DEPRECATED_reportError(CodeTooComplex{}, location);
    }

    return borrow;
}

TypeId ConstraintSolver::DEPRECATED_resolveModule(const ModuleInfo& info, const Location& location)
{
    if (info.name.empty())
    {
        DEPRECATED_reportError(UnknownRequire{}, location);
        return builtinTypes->errorType;
    }

    for (const auto& [location, path] : requireCycles)
    {
        if (!path.empty() && path.front() == info.name)
            return builtinTypes->anyType;
    }

    ModulePtr module = moduleResolver->getModule(info.name);
    if (!module)
    {
        if (!moduleResolver->moduleExists(info.name) && !info.optional)
            DEPRECATED_reportError(UnknownRequire{moduleResolver->getHumanReadableModuleName(info.name)}, location);

        return builtinTypes->errorType;
    }

    if (module->type != SourceCode::Type::Module)
    {
        DEPRECATED_reportError(IllegalRequire{module->humanReadableName, "Module is not a ModuleScript. It cannot be required."}, location);
        return builtinTypes->errorType;
    }

    TypePackId modulePack = module->returnType;
    if (get<ErrorTypePack>(modulePack))
        return builtinTypes->errorType;

    std::optional<TypeId> moduleType = first(modulePack);
    if (!moduleType)
    {
        DEPRECATED_reportError(IllegalRequire{module->humanReadableName, "Module does not return exactly 1 value. It cannot be required."}, location);
        return builtinTypes->errorType;
    }

    return *moduleType;
}

TypeId ConstraintSolver::resolveModule(const ModuleInfo& info, const Location& location, const ModuleName& moduleName)
{
    if (info.name.empty())
    {
        reportError(UnknownRequire{}, location, moduleName);
        return builtinTypes->errorType;
    }

    for (const auto& [location, path] : requireCycles)
    {
        if (!path.empty() && path.front() == info.name)
            return builtinTypes->anyType;
    }

    ModulePtr module = moduleResolver->getModule(info.name);
    if (!module)
    {
        if (!moduleResolver->moduleExists(info.name) && !info.optional)
            reportError(UnknownRequire{moduleResolver->getHumanReadableModuleName(info.name)}, location, moduleName);

        return builtinTypes->errorType;
    }

    if (module->type != SourceCode::Type::Module)
    {
        reportError(IllegalRequire{module->humanReadableName, "Module is not a ModuleScript. It cannot be required."}, location, moduleName);
        return builtinTypes->errorType;
    }

    TypePackId modulePack = module->returnType;
    if (get<ErrorTypePack>(modulePack))
        return builtinTypes->errorType;

    std::optional<TypeId> moduleType = first(modulePack);
    if (!moduleType)
    {
        reportError(
            IllegalRequire{module->humanReadableName, "Module does not return exactly 1 value. It cannot be required."}, location, moduleName
        );
        return builtinTypes->errorType;
    }

    return *moduleType;
}

void ConstraintSolver::reportError(TypeErrorData&& data, const Location& location, const ModuleName& errorModule)
{
    LUAU_ASSERT(FFlag::LuauCyclicRequireTypeInference);
    errors.emplace_back(location, std::move(data));
    errors.back().moduleName = errorModule.empty() ? *representativeModuleName : errorModule;
}

void ConstraintSolver::DEPRECATED_reportError(TypeErrorData&& data, const Location& location)
{
    LUAU_ASSERT(!FFlag::LuauCyclicRequireTypeInference);
    errors.emplace_back(location, std::move(data));
    errors.back().moduleName = module->name;
}

void ConstraintSolver::DEPRECATED_reportError(TypeError e)
{
    LUAU_ASSERT(!FFlag::LuauCyclicRequireTypeInference);
    errors.emplace_back(std::move(e));
    errors.back().moduleName = module->name;
}

void ConstraintSolver::DEPRECATED_reportError(TypeError e, const ModuleName& errorModule)
{
    LUAU_ASSERT(!FFlag::LuauCyclicRequireTypeInference);
    errors.emplace_back(std::move(e));
    errors.back().moduleName = errorModule.empty() ? *representativeModuleName : errorModule;
}

bool ConstraintSolver::hasUnresolvedConstraints(TypeId ty)
{
    ty = follow(ty);
    return cgraph->hasUnsolvedDependencies(ty);
}

TypeId ConstraintSolver::simplifyIntersection(NotNull<Scope> scope, Location location, TypeId left, TypeId right)
{
    return ::Luau::simplifyIntersection(builtinTypes, arena, left, right).result;
}

TypeId ConstraintSolver::simplifyIntersection(NotNull<Scope> scope, Location location, TypeIds parts)
{
    return ::Luau::simplifyIntersection(builtinTypes, arena, std::move(parts)).result;
}

TypeId ConstraintSolver::simplifyUnion(NotNull<Scope> scope, Location location, TypeId left, TypeId right)
{
    return ::Luau::simplifyUnion(builtinTypes, arena, left, right).result;
}

TypePackId ConstraintSolver::anyifyModuleReturnTypePackGenerics(TypePackId tp)
{
    tp = follow(tp);

    if (const VariadicTypePack* vtp = get<VariadicTypePack>(tp))
    {
        TypeId ty = follow(vtp->ty);
        return get<GenericType>(ty) ? builtinTypes->anyTypePack : tp;
    }

    if (!get<TypePack>(follow(tp)))
        return tp;

    std::vector<TypeId> resultTypes;
    std::optional<TypePackId> resultTail;

    TypePackIterator it = begin(tp);

    for (TypePackIterator e = end(tp); it != e; ++it)
    {
        TypeId ty = follow(*it);
        resultTypes.push_back(get<GenericType>(ty) ? builtinTypes->anyType : ty);
    }

    if (std::optional<TypePackId> tail = it.tail())
        resultTail = anyifyModuleReturnTypePackGenerics(*tail);

    return arena->addTypePack(std::move(resultTypes), resultTail);
}

LUAU_NOINLINE void ConstraintSolver::throwTimeLimitError() const
{
    if (FFlag::LuauCyclicRequireTypeInference)
        throw TimeLimitError(*representativeModuleName);
    else
        throw TimeLimitError(module->name);
}

LUAU_NOINLINE void ConstraintSolver::throwUserCancelError() const
{
    if (FFlag::LuauCyclicRequireTypeInference)
        throw UserCancelError(*representativeModuleName);
    else
        throw UserCancelError(module->name);
}

// Instantiate private template implementations for external callers
template bool ConstraintSolver::unify(NotNull<const Constraint> constraint, TypeId subTy, TypeId superTy);
template bool ConstraintSolver::unify(NotNull<const Constraint> constraint, TypePackId subTy, TypePackId superTy);

std::vector<NotNull<Constraint>> borrowConstraints(const std::vector<ConstraintPtr>& constraints)
{
    std::vector<NotNull<Constraint>> result;
    result.reserve(constraints.size());

    for (const auto& c : constraints)
        result.emplace_back(c.get());

    return result;
}

void dump(ConstraintSolver* cs, ToStringOptions& opts)
{
    cs->cgraph->dumpWith(cs->unsolvedConstraints, opts);
}

} // namespace Luau
