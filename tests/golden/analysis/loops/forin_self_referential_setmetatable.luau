--!golden fflags=LuauIterableMetatableSelfReference=true
x = setmetatable(x, {})
for _ in x do 
    local _ty: _luau_print<typeof(_)>
end
