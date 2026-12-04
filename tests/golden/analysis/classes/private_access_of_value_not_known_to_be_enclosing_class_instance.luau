--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function viaUnannotated(self, other)
        return other._cents
    end

    function viaTable(self, other: { _cents: number })
        return other._cents
    end

    function viaUnion(self, other: Money | { _cents: number })
        return other._cents
    end
end

local m = Money(1)
pcall(Money.viaUnannotated, m, { _cents = 2 })
pcall(Money.viaTable, m, { _cents = 3 })
pcall(Money.viaUnion, m, { _cents = 4 })
