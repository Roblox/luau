--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number
    private _label: string?
    function __init(self, cents: number)
        self._cents = cents
    end
    function inspect(self)
        local _: _luau_print<typeof(self._cents)> 
        local _: _luau_print<typeof(self._label)>
    end
end