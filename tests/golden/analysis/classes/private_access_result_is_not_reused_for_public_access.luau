--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

-- The class body is checked first, so its private lookup of '_cents' on
-- 'Money' must not be reused for the public lookup in 'outside'.
class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function peek(self, m: Money)
        return m._cents
    end
end

local function outside(m: Money)
    return m._cents
end

-- A failed lookup is 'any', so this annotation only errors if the private
-- field's 'number' type leaked out of the class.
local _leaked: string = outside(Money(3))
