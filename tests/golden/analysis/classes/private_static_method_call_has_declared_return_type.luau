--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Vec
    private _x: number

    private function _make(x: number): Vec
        return Vec(x)
    end

    function __init(self, x: number)
        self._x = x
    end

    function inspect(self)
        local _: _luau_print<typeof(Vec._make(self._x))>
    end
end
