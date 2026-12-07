print("start")
local ok = pcall(function() while true do end end)      -- pcall cannot catch the instruction limit
print("not reached", ok)
