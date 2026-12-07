-- Control flow: if, while, repeat, the two kinds of for, break, scope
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

-- Numeric for
local s = 0
for i = 1, 10 do s = s + i end
eq(s, 55)
local c = 0
for i = 10, 1, -1 do c = c + 1 end
eq(c, 10)
c = 0
for i = 1, 0 do c = c + 1 end
for i = 3, 1 do c = c + 1 end
for i = 1, 3, -1 do c = c + 1 end
eq(c, 0)
c = 0
for i = 1, 3 do i = i * 10; c = c + 1 end      -- changing the loop variable does not change the count
eq(c, 3)
local xs = {}
for x = 0, 1, 0.25 do xs[#xs + 1] = x end
eq(#xs, 5); eq(xs[5], 1.0); eq(math.type(xs[1]), "float")
c = 0
for i = 1, 3.5 do c = c + 1; eq(math.type(i), "integer") end
eq(c, 3)
c = 0
for i = math.maxinteger - 2, math.maxinteger do c = c + 1 end      -- must not become an endless loop because of overflow
eq(c, 3)
c = 0
for i = math.mininteger, math.mininteger + 2 do c = c + 1 end
eq(c, 3)
c = 0
for i = math.mininteger + 2, math.mininteger, -1 do c = c + 1 end
eq(c, 3)
c = 0
for i = 1, math.huge do c = c + 1; if c == 5 then break end end
eq(c, 5)
c = 0
for i = 1, -math.huge do c = c + 1 end
for i = 1, 0 / 0 do c = c + 1 end
eq(c, 0)
c = 0
for i = 1.0, 3 do c = c + 1; eq(math.type(i), "float") end
eq(c, 3)
c = 0
for i = 5, 1, -2 do c = c + i end
eq(c, 9)
fails(function() for i = 1, 10, 0 do end end, "'for' step is zero")
fails(function() for i = "a", 10 do end end, "'for' initial value must be a number")
fails(function() for i = 1, {} do end end, "'for' limit must be a number")
fails(function() for i = 1, 2, "x" do end end, "'for' step must be a number")

-- while and break
local i = 0
while i < 10 do i = i + 1; if i == 7 then break end end
eq(i, 7)
c = 0
for a = 1, 3 do
  for b = 1, 3 do
    if b == 2 then break end      -- leaves only the inner loop
    c = c + 1
  end
end
eq(c, 3)
i = 0
while true do
  local a, b = i, i * 2
  i = i + 1
  if a + b > 10 then break end
end
eq(i, 5)

-- repeat: the condition can see local variables of the loop body
i = 0
repeat local j = i; i = i + 1 until j >= 3
eq(i, 4)
i = 0
repeat i = i + 1; if i == 2 then break end until false
eq(i, 2)
c = 0
repeat c = c + 1 until true
eq(c, 1)

-- Closures in loops: each round has a new variable
local fns = {}
for k = 1, 3 do fns[k] = function() return k end end
eq(fns[1](), 1); eq(fns[2](), 2); eq(fns[3](), 3)
local k = 0
while k < 3 do
  k = k + 1
  local v = k * 10
  fns[k] = function() v = v + 1; return v end
end
eq(fns[1](), 11); eq(fns[1](), 12); eq(fns[3](), 31)
local j = 0
repeat
  j = j + 1
  local w = j
  fns[j] = function() return w end
until w >= 3
eq(fns[2](), 2); eq(fns[3](), 3)
for _, name in ipairs({"a", "b"}) do fns[name] = function() return name end end
eq(fns.a(), "a"); eq(fns.b(), "b")
for q = 1, 3 do
  local captured = q
  fns[q] = function() return captured end
  if q == 2 then break end        -- also keep the variable captured by the closure on break
end
eq(fns[1](), 1); eq(fns[2](), 2)

-- Generic for
local t = {10, 20, 30, x = 1, y = 2}
s, c = 0, 0
for key, val in pairs(t) do s = s + val; c = c + 1 end
eq(s, 63); eq(c, 5)
c = 0
for idx, val in ipairs({1, 2, nil, 4}) do c = c + 1 end
eq(c, 2)
local function range(m)
  local cur = 0
  return function() cur = cur + 1; if cur <= m then return cur end end
end
s = 0
for v in range(5) do s = s + v end
eq(s, 15)
local function iter(tab, idx)
  idx = idx + 1
  if tab[idx] then return idx, tab[idx] end
end
s = 0
for idx, v in iter, {10, 20, 30}, 0 do s = s + idx * v end
eq(s, 140)
s = 0
for a, b, c3 in function(_, prev) if prev < 3 then return prev + 1, prev + 2 end end, nil, 0 do
  s = s + a + b; eq(c3, nil)
end
eq(s, 15)
for v in range(10) do if v == 3 then s = v; break end end
eq(s, 3)
fails(function() for x in 5 do end end, "attempt to call a number value")

-- if / elseif / else
local function grade(x)
  if x >= 90 then return "A" elseif x >= 80 then return "B" elseif x >= 70 then return "C" else return "D" end
end
eq(grade(95), "A"); eq(grade(85), "B"); eq(grade(75), "C"); eq(grade(5), "D")
local r
if nil then r = 1 elseif false then r = 2 end
eq(r, nil)
if 0 then r = "zero is true" end
eq(r, "zero is true")

-- Scope and shadowing
local x = 1
do local x = 2; eq(x, 2); do local x = 3; eq(x, 3) end; eq(x, 2) end
eq(x, 1)
local y = y            -- the y on the right is the global variable
eq(y, nil)
local a1, a2 = 1
eq(a1, 1); eq(a2, nil)
local b1, b2 = 1, 2, 3
;;; local semi = 1; eq(semi, 1);

-- Many local variables and a very long elseif
local function many(v)
  local l1, l2, l3, l4, l5, l6, l7, l8, l9, l10 = 1, 2, 3, 4, 5, 6, 7, 8, 9, 10
  if v == 1 then return l1 elseif v == 2 then return l2 elseif v == 3 then return l3 elseif v == 4 then return l4
  elseif v == 5 then return l5 elseif v == 6 then return l6 elseif v == 7 then return l7 elseif v == 8 then return l8
  elseif v == 9 then return l9 else return l10 end
end
for v = 1, 10 do eq(many(v), v) end

-- numeric for with a NaN limit or start: the loop does not run
do
  local runs = 0
  for _ = 1, 0/0, 1.0 do runs = runs + 1 end
  for _ = 0/0, 10 do runs = runs + 1 end
  for _ = 1.0, 0/0, -1 do runs = runs + 1 end
  eq(runs, 0)
  for _ = 1.0, 3 do runs = runs + 1 end
  for _ = 3.0, 1, -1 do runs = runs + 1 end
  eq(runs, 6)
end

print("control ok", n)
