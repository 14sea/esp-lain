-- The limit is very low, but few objects are alive: the collector must let it finish
local last
for i = 1, 20000 do last = ("y"):rep(1000) .. i end
print("mem ok", #last)
