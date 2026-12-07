-- Tables: constructors, array and hash parts, length, traversal, table library
local n = 0
local function eq(a, b)
  n = n + 1
  if a ~= b then error("check " .. n .. ": got " .. tostring(a) .. ", want " .. tostring(b), 2) end
end
local function fails(f, text)
  n = n + 1
  local ok, msg = pcall(f)
  if ok then error("check " .. n .. ": no error", 2) end
  if not string.find(tostring(msg), text, 1, true) then error("check " .. n .. ": got '" .. tostring(msg) .. "'", 2) end
end
local function count(t) local c = 0; for _ in pairs(t) do c = c + 1 end; return c end

-- Constructors
local t = {1, 2, 3, x = "a", [10] = "ten", ["key with space"] = true, [1 + 1 + 1 + 1] = "four"}
eq(#t, 4); eq(t.x, "a"); eq(t[10], "ten"); eq(t["key with space"], true); eq(t[4], "four")
t = {1, 2; 3, }
eq(#t, 3)
t = {{1, 2}, {3, {4, 5}}}
eq(t[2][2][1], 4)
t = {[1] = "a", [2] = "b", "c"}       -- positional items are stored last and overwrite [1]
eq(t[1], "c"); eq(t[2], "b")
t = {}
eq(#t, 0); eq(next(t), nil)
local big = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
  31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60,
  61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90,
  91, 92, 93, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, k = "v", 106, 107}
eq(#big, 107); eq(big[51], 51); eq(big[107], 107); eq(big.k, "v")
local function three() return 1, 2, 3 end
eq(#{three()}, 3); eq(#{three(), three()}, 4); eq(#{0, three()}, 4); eq(#{three(), }, 3)

-- Length and array part
t = {1, 2, 3}
t[#t + 1] = 4
eq(#t, 4)
t[#t] = nil
eq(#t, 3)
eq(#{n = 1}, 0)
t = {}
t[1] = 1; t[2] = 2; t[4] = 4
eq(#t, 2)
t[3] = 3                -- fills the gap, and the 4 after it joins in
eq(#t, 4)
t = {}
for i = 10, 1, -1 do t[i] = i end      -- fill backwards
eq(#t, 10)
local s = 0
for i = 1, #t do s = s + t[i] end
eq(s, 55)
t = {}
for i = 1, 10000 do t[i] = i end
eq(#t, 10000)
for i = #t, 1, -1 do t[i] = nil end
eq(#t, 0); eq(next(t), nil)
t = {1, 2, 3, 4, 5}
t[5] = nil; t[3] = nil; t[4] = nil       -- nil values at the end are removed together
eq(#t, 2)
t[0] = "zero"; t[-1] = "neg"
eq(t[0], "zero"); eq(t[-1], "neg"); eq(#t, 2)

-- Key types
t = {}
t[1.0] = "a"
eq(t[1], "a"); eq(#t, 1)
t[2 ^ 53] = "big"
eq(t[1 << 53], "big")
t[1.5] = "f"
eq(t[1.5], "f"); eq(t[3 / 2], "f")
local kf, kt = function() end, {}
t[true] = 1; t[false] = 0; t[kf] = "fn"; t[kt] = "tbl"; t[print] = "builtin"
eq(t[true], 1); eq(t[false], 0); eq(t[kf], "fn"); eq(t[kt], "tbl"); eq(t[{}], nil); eq(t[print], "builtin")
t["ab"] = 1
eq(t["a" .. "b"], 1)
t["1"] = "str"
eq(t[1], "a"); eq(t["1"], "str")
eq(t[nil], nil); eq(t[0 / 0], nil)
fails(function() t[nil] = 1 end, "table index is nil")
fails(function() t[0 / 0] = 1 end, "table index is NaN")
fails(function() local q = 5; q.x = 1 end, "attempt to index a number value")
fails(function() local q = 5; return q.x end, "attempt to index a number value")
fails(function() local q = {}; return q.a.b end, "attempt to index a nil value (key 'b')")

-- Traversal
t = {10, 20, 30, a = 1, b = 2}
s = 0
local keys = 0
for k, v in pairs(t) do s = s + v; keys = keys + 1 end
eq(s, 63); eq(keys, 5)
for k in pairs(t) do t[k] = nil end      -- delete while traversing
eq(next(t), nil); eq(#t, 0)
t = {}
for i = 1, 1000 do t["k" .. i] = i end
eq(count(t), 1000)
for i = 2, 1000, 2 do t["k" .. i] = nil end
eq(count(t), 500)
s = 0
for _, v in pairs(t) do s = s + v end
eq(s, 250000)
for i = 1, 1000 do t["n" .. i] = i end   -- insert many items again after deleting (rebuilds the hash)
eq(count(t), 1500); eq(t.k1, 1); eq(t.k2, nil); eq(t.n1000, 1000)
local k1, v1 = next({5})
eq(k1, 1); eq(v1, 5)
eq(next({5}, 1), nil)
fails(function() return next({}, "nokey") end, "invalid key to 'next'")
fails(function() return pairs(nil) end, "table expected")
t = {}
for i = 1, 100 do t[i] = i end
for k, v in pairs(t) do if v % 2 == 0 then t[k] = nil end end
eq(count(t), 50)
s = 0
for i, v in ipairs({1, 2, 3}) do s = s + i * v end
eq(s, 14)

-- References
local a = {}
local b = a
b.x = 1
eq(a.x, 1); eq(a == b, true)
a.self = a
eq(a.self.self.x, 1)

-- Multiple assignment
local m = {1, 2}
m[1], m[2] = m[2], m[1]
eq(m[1], 2); eq(m[2], 1)
local i = 1
i, m[i] = i + 1, 20         -- m[i] uses the i from before the assignment
eq(i, 2); eq(m[1], 20)
local p, q = {}, {}
p.x, q.y, p.z = 1, 2
eq(p.x, 1); eq(q.y, 2); eq(p.z, nil)
p.a, p.b, p.c = three()
eq(p.c, 3)
local x, y, z = 1, 2, 3
x, y, z = z, x, y
eq(x, 3); eq(y, 1); eq(z, 2)
gx, p.g, gy = 7, 8, 9
eq(gx, 7); eq(p.g, 8); eq(gy, 9)

-- table.insert / remove
t = {}
table.insert(t, "a"); table.insert(t, "c"); table.insert(t, 2, "b"); table.insert(t, 1, "z")
eq(table.concat(t), "zabc")
eq(table.remove(t), "c"); eq(table.remove(t, 1), "z"); eq(table.concat(t), "ab")
eq(table.remove({}), nil); eq(table.remove(t, 2), "b"); eq(#t, 1)
eq(table.remove(t, 2), nil); eq(#t, 1)
fails(function() table.insert(t, 5, "x") end, "position out of bounds")
fails(function() table.insert(t, 1, 2, 3) end, "wrong number of arguments")
fails(function() table.remove(t, 7) end, "position out of bounds")
local queue = {}
for v = 1, 5 do table.insert(queue, v) end
s = ""
while #queue > 0 do s = s .. table.remove(queue, 1) end
eq(s, "12345")

-- table.concat / unpack / pack
eq(table.concat({1, 2, 3}, ", "), "1, 2, 3"); eq(table.concat({}), ""); eq(table.concat({"a"}, "x"), "a")
eq(table.concat({1, 2, 3, 4}, "-", 2, 3), "2-3"); eq(table.concat({1.5, "x"}), "1.5x"); eq(table.concat({1, 2}, "", 3), "")
fails(function() table.concat({1, {}, 3}) end, "invalid value (at index 2) in table for 'concat'")
local u1, u2, u3 = table.unpack({1, 2, 3})
eq(u1 + u2 + u3, 6)
eq(select("#", table.unpack({}, 1, 3)), 3); eq(select("#", table.unpack({1, 2, 3}, 2)), 2); eq(select("#", table.unpack({})), 0)
eq(unpack({7, 8}), 7)
eq(table.pack().n, 0); eq(table.pack(nil, nil).n, 2)
local function apply(f, args) return f(table.unpack(args)) end
eq(apply(math.max, {3, 9, 4}), 9)

-- table.sort
t = {5, 2, 8, 1, 9, 3}
table.sort(t)
eq(table.concat(t, ","), "1,2,3,5,8,9")
table.sort(t, function(l, r) return l > r end)
eq(table.concat(t, ","), "9,8,5,3,2,1")
t = {"pear", "apple", "fig"}
table.sort(t)
eq(table.concat(t, ","), "apple,fig,pear")
t = {}
math.randomseed(7)
for v = 1, 300 do t[v] = math.random(1, 1000) end
table.sort(t)
for v = 2, #t do assert(t[v - 1] <= t[v]) end
local recs = {{n = "b", v = 2}, {n = "a", v = 3}, {n = "c", v = 1}}
table.sort(recs, function(l, r) return l.v < r.v end)
eq(recs[1].n, "c"); eq(recs[3].n, "a")
table.sort({}); table.sort({1})
t = {3, 1, 2}
table.sort(t, function() return true end)      -- a wrong comparison function must not crash the interpreter
eq(#t, 3)
fails(function() table.sort({1, "x", 2}) end, "attempt to compare")
fails(function() table.sort({3, 2, 1}, function() error("in cmp") end) end, "in cmp")
t = {1.5, 1, 2, 0.5}
table.sort(t)
eq(t[1], 0.5); eq(t[4], 2)

-- The raw functions
t = {1, 2}
eq(rawlen(t), 2); eq(rawget(t, 1), 1); eq(rawset(t, 3, 3), t); eq(#t, 3); eq(rawequal(t, t), true); eq(rawlen("abc"), 3)

print("tables ok", n)
