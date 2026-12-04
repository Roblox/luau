--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class MethodFirst
    private function _m(self) end
    public x: number
end

class FieldFirst
    public x: number
    private function _m(self) end
end

local _a = MethodFirst { x = 1 }
local _b = FieldFirst { x = 1 }
local _c = MethodFirst {}
local _d = FieldFirst {}
