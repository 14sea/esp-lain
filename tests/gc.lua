-- Garbage collection: garbage is collected, objects still in use are not collected by mistake
local n = 0
local function eq(a, b)
  n = n + 1
  if a ~= b then error("check " .. n .. ": got " .. tostring(a) .. ", want " .. tostring(b), 2) end
end

collectgarbage()
local base = collectgarbage("count")

-- Many short-lived objects
for i = 1, 5000 do
  local t = {i, tostring(i), {i}}
  local s = "garbage " .. i
  local f = function() return t, s end
end
collectgarbage()
eq(collectgarbage("count") - base < 20, true)

-- Circular references are also collected
for i = 1, 2000 do
  local a, b = {}, {}
  a.other = b; b.other = a; a.self = a
  a.fn = function() return b end
end
collectgarbage()
eq(collectgarbage("count") - base < 20, true)

-- Things still in use: tables, string keys, closures, upvalues
local keep = {}
for i = 1, 500 do
  keep[i] = {id = i, name = "item" .. i, get = function() return i * 2 end}
  keep["key" .. i] = "value" .. i
end
for i = 1, 3000 do local junk = {i, "junk" .. i} end
collectgarbage()
for i = 1, 500 do
  assert(keep[i].id == i and keep[i].name == "item" .. i and keep[i].get() == i * 2)
  assert(keep["key" .. i] == "value" .. i)
end
eq(#keep, 500)

-- A very long linked list (marking must not use recursion)
local head
for i = 1, 3000 do head = {next = head, v = i} end
collectgarbage()
local len, sum, node = 0, 0, head
while node do len = len + 1; sum = sum + node.v; node = node.next end
eq(len, 3000); eq(sum, 4501500)
head = nil
collectgarbage()

-- Closed upvalues
local function make()
  local big = ("x"):rep(1000)
  return function() return #big end
end
local fs = {}
for i = 1, 50 do fs[i] = make() end
collectgarbage()
for i = 1, 50 do assert(fs[i]() == 1000) end

-- After collection, memory returns to about the original level
keep, fs = nil, nil
collectgarbage()
eq(collectgarbage("count") - base < 20, true)

-- A table is reached by the collector while it grows
local grow = {}
for i = 1, 2000 do grow[i] = {i}; grow["s" .. i] = {i} end
local ok = true
for i = 1, 2000 do if grow[i][1] ~= i or grow["s" .. i][1] ~= i then ok = false end end
eq(ok, true)

-- Allocate memory inside the comparison function during sort
local arr = {}
for i = 1, 200 do arr[i] = {k = (i * 7919) % 1000} end
table.sort(arr, function(l, r) local tmp = {l.k, r.k}; return tmp[1] < tmp[2] end)
for i = 2, #arr do assert(arr[i - 1].k <= arr[i].k) end

print("gc ok", n)
