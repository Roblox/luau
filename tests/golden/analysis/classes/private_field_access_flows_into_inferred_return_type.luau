--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function cents(self)
        return self._cents
    end
end

local c = Money(5):cents()
local _: _luau_print<typeof(c)>
