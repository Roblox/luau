--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Dollar
    private _cents: number
end

class Money
    private _cents: number

    function refine(inst: Money?): number?
        if inst ~= nil then 
            return inst._cents
        else
            return nil
        end
    end

    function refine_union(inst: Money | Dollar)
        print(inst._cents)
        if class.isinstance(inst, Dollar) then
            return inst._cents
        else
            return inst._cents
        end
    end
end
