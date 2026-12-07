print("start")
local t = {}
local ok = pcall(function() for i = 1, 100000000 do t[i] = ("x"):rep(1000) .. i end end)
print("not reached", ok)
