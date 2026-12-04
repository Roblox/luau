--!golden fflags=LuauFillInUninitializedGlobals
local function g<T...>(...: T...)
    return setmetatable(...)
end
return g
