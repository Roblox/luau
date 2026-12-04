--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Vec
    private _x: number
    private _y: number

    private function _magnitudeOf(x: number, y: number): number
        return math.sqrt(x * x + y * y)
    end

    function __init(self, x: number, y: number)
        self._x = x
        self._y = y
    end

    function magnitude(self): number
        return Vec._magnitudeOf(self._x, self._y)
    end
end

local _m: number = Vec(3, 4):magnitude()
