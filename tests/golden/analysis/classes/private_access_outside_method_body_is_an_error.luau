--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Point
    private _x: number

    private function _origin()
        return Point(0)
    end

    function __init(self, x: number)
        self._x = x
    end
end

local p = Point(1)
local _x = p._x
local _origin = Point._origin()
