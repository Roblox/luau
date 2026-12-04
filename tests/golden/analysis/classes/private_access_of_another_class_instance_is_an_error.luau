--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Secret
    private _value: number

    private function _helper(self)
        return self._value
    end

    function __init(self, value: number)
        self._value = value
    end
end

class Snoop
    function peek(self, secret: Secret)
        local _value = secret._value
        local _helped = secret:_helper()
    end
end
