--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Secret
    private _value: number

    private function _make(value: number)
        return Secret(value)
    end

    function __init(self, value: number)
        self._value = value
    end
end

class Snoop
    public total: number

    function peek(self)
        local _secret = Secret._make(1)
    end
end
