--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function centsOf(self, other)
        return other._cents
    end
end

local _: _luau_print<typeof(Money.centsOf)>
local _ = Money(1):centsOf(Money(2))
