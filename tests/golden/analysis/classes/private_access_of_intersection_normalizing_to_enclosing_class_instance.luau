--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

-- Both receivers normalize to exactly Money, so these accesses are legal, but this is weird style so we don't currently support it (CLI-239964)
class Money
    private _cents: number

    function __init(self, cents: number)
        self._cents = cents
    end

    function viaSelfIntersection(self, other: Money & Money)
        return other._cents
    end

    function viaIntersectionWithUnknown(self, other: Money & unknown)
        return other._cents
    end
end

local m = Money(1)
print(m:viaSelfIntersection(Money(2)))
print(m:viaIntersectionWithUnknown(Money(3)))
