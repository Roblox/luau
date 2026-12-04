--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

-- '_data' names a private member of the enclosing class, so this compiles.
-- Whether the receiver really is a Cache is only known at runtime.
class Cache
    private _data: any

    function __init(self)
        self._data = {}
    end

    function read(self)
        return self._data._data
    end
end

Cache():read()
