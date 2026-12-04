--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

local function getStuff(): any
    return nil
end

class Cache
    private _data: any

    function __init(self)
        self._data = getStuff()
    end

    function read(self)
        local t: any = getStuff()
        local _ = t._cache
        return self._data._inner
    end
end
