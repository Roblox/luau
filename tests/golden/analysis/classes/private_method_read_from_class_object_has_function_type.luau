--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    private function _doubled(self): number
        return self._cents * 2
    end

    private function _fromDollars(dollars: number): Money
        return Money(dollars * 100)
    end

    function __init(self, cents: number)
        self._cents = cents
    end

    function inspect(self)
        local _: _luau_print<typeof(Money._doubled)>
        local _: _luau_print<typeof(Money._fromDollars)>
    end
end
