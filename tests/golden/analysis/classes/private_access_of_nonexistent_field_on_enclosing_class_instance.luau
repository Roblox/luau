--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function dollars(self, other: Money)
        local _mine = self._dollars
        local _theirs = other._dollars
        self:_round()
    end
end

Money(1):dollars(Money(2))
