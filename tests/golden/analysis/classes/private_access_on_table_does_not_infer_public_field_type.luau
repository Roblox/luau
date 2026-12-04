--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Reader
    function fromLiteral(self)
        local t = { _x = 1 }
        return t._x
    end

    function fromAnnotated(self, t: { _x: number })
        return t._x
    end
end

local _: _luau_print<typeof(Reader.fromLiteral)>
local _: _luau_print<typeof(Reader.fromAnnotated)>
