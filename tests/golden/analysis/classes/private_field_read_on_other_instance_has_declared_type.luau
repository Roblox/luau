--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function centsOf(self, other: Money)
        local _: _luau_print<typeof(other._cents)>
    end
end
