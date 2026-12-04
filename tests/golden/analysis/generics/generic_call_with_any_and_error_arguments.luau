local function identity<T>(value: T): T
    return value
end

local function pair<A, B>(first: A, second: B): (A, B)
    return first, second
end

local function apply<T, U>(f: (T) -> U, value: T): U
    return f(value)
end

local anything: any = 1
local fromAny = identity(anything)
local p1, p2 = pair(anything, "two")
local applied: any = apply(identity, anything)
local fromError = identity(doesNotExist)

local _: _luau_print<typeof(fromAny)>
local _: _luau_print<typeof(p1)>
local _: _luau_print<typeof(p2)>
local _: _luau_print<typeof(applied)>
local _: _luau_print<typeof(fromError)>

return fromAny, p1, p2, applied, fromError
