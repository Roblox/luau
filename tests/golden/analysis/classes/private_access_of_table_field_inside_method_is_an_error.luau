--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

local Util = {}
function Util._helper(): string
    return "help"
end

class Reader
    function read(self)
        local t = { _x = 1 }
        return t._x
    end

    function help(self)
        return Util._helper()
    end
end

Reader{}:help()
Reader{}:read()
