--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Vault
    private _gold: number

    private function _audit(self): number
        return self._gold
    end

    private function _empty(): Vault
        return Vault(0)
    end

    function __init(self, gold: number)
        self._gold = gold
    end

    function inspector(self)
        local class Inspector
            private _seen: number

            function __init(self, vault: Vault)
                self._seen = vault._gold + vault:_audit()
            end

            function compare(self, vault: Vault): boolean
                local empty: Vault = Vault._empty()
                return self._seen == vault._gold + empty:_audit()
            end
        end

        return Inspector(self)
    end
end

local vault = Vault(10)
assert(vault:inspector():compare(vault) == false)
