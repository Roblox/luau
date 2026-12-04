--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    private function _fromCents(cents: number): Money
        return Money(cents)
    end

    function __init(self, cents: number)
        self._cents = cents
    end
end

local m = Money(5)
local _c = m._centz
m._centz = 1
local _f = Money._fromCentz
