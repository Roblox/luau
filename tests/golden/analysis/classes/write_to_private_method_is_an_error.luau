--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Helper
    private function _helper(self) end

    function patch(self)
        self._helper = function(self) end
        Helper._helper = function(self) end
    end
end
