--!golden fflags=DebugLuauUserDefinedClasses=true,DebugLuauUserDefinedClassesRuntime=true

class Account
    private _balance: number
    private _owner: string?

    function __init(self, balance: number)
        self._balance = "lots"
        self._balance = balance
    end

    function rename(self, owner: string?)
        self._owner = 42
        self._owner = owner
        self._owner = nil
    end

    function drain(self, other: Account)
        other._balance = true
        other._balance = 0
    end
end

local a = Account(100)
a:rename("ada")
a:drain(Account(5))
