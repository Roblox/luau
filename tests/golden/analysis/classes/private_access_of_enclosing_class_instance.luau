--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    private function _doubled(self): number
        return self._cents * 2
    end

    function __init(self, cents: number)
        self._cents = cents
    end

    function plus(self, other: Money): Money
        return Money(self._cents + other._cents)
    end

    function doubled(self): number
        return self:_doubled()
    end

    function setCents(self, cents: number)
        self._cents = cents
    end
end

local m = Money(150):plus(Money(25))
m:setCents(m:doubled())
