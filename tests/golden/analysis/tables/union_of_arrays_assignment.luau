local SplitString: { string } | { number } = {"1", "2", "3"}

SplitString[1] = 2
SplitString[2] = true
SplitString[3] = {SplitString}
SplitString = {true, false}
