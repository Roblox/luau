--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Point
    public label: string
    private _x: number
    private _y: number
end

local _p = Point { label = "origin" }
