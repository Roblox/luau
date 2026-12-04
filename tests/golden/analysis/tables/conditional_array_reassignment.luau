local SplitString: { string } = {"1", "2", "3"}

if true then
    SplitString = {"1","2","3"}
end

SplitString[1] = 2
SplitString[2] = true
SplitString[3] = {SplitString}
SplitString = {1,2,3}