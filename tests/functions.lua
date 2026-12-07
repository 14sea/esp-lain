-- Functions: multiple results, varargs, closures, methods, pcall and error
local n = 0
local function eq(a, b)
  n = n + 1
  if a ~= b then error("check " .. n .. ": got " .. tostring(a) .. ", want " .. tostring(b), 2) end
end
local function has(msg, text)
  n = n + 1
  if not string.find(tostring(msg), text, 1, true) then error("check " .. n .. ": got '" .. tostring(msg) .. "'", 2) end
end
local function count(...) return select("#", ...) end

-- Multiple results and adjusting the count
local function f() return 1, 2 end
local function none() end
local a, b, c = f()
eq(a, 1); eq(b, 2); eq(c, nil)
a, b, c = f(), 10
eq(a, 1); eq(b, 10); eq(c, nil)
a, b, c = 0, f()
eq(a, 0); eq(b, 1); eq(c, 2)
eq(count(f()), 2); eq(count(f(), f()), 3); eq(count((f())), 1); eq(count(none()), 0); eq(count(none(), 1), 2)
eq(#{f(), f()}, 3); eq(#{f(), nil}, 1); eq(#{(f())}, 1); eq(#{f(), f(), x = 1}, 2); eq(#{x = 1, f(), f()}, 3)
local function pass() return f() end
local function one() return (f()) end
eq(count(pass()), 2); eq(count(one()), 1)
a = none()
eq(a, nil)
a, b = 1, 2, 3
eq(b, 2)
local t = {none(), 5}
eq(t[1], nil); eq(t[2], 5)
a, b = (function() return 7, 8, 9 end)()
eq(a + b, 15)

-- Varargs
local function va(...)
  local x, y = ...
  return select("#", ...), x, y
end
local cnt, x, y = va(1, nil, 3)
eq(cnt, 3); eq(x, 1); eq(y, nil)
eq(count(va()), 3)
local function mid(...) return count(..., "x") end
eq(mid(1, 2, 3), 2)
local function tail(...) return count("x", ...) end
eq(tail(1, 2, 3), 4)
local function tbl(...) return {...} end
eq(#tbl(1, 2, 3), 3); eq(#tbl(), 0)
local p = table.pack(1, nil, 3)
eq(p.n, 3); eq(p[3], 3)
local function fixed(a1, a2, ...) return a1, a2, select("#", ...) end
local r1, r2, r3 = fixed(1)
eq(r1, 1); eq(r2, nil); eq(r3, 0)
r1, r2, r3 = fixed(1, 2, 3, 4, 5)
eq(r3, 3)
local function sum(...)
  local s = 0
  for i = 1, select("#", ...) do s = s + (select(i, ...)) end
  return s
end
eq(sum(1, 2, 3, 4), 10); eq(sum(), 0)
eq(select(-1, "a", "b", "c"), "c"); eq(count(select(2, "a", "b", "c")), 2)
local function forward(...) return va(...) end
eq((forward(9, 8)), 2)

-- Too many or too few arguments
local function two(p1, p2) return p1, p2 end
a, b = two(1)
eq(a, 1); eq(b, nil)
a, b = two(1, 2, 3)
eq(b, 2)

-- Recursion
local function fact(k) if k <= 1 then return 1 end return k * fact(k - 1) end
eq(fact(10), 3628800)
local even, odd
function even(k) if k == 0 then return true end return odd(k - 1) end
function odd(k) if k == 0 then return false end return even(k - 1) end
eq(even(50), true); eq(odd(7), true)

-- Closures and upvalues
local function counter()
  local v = 0
  return function() v = v + 1; return v end, function() return v end
end
local inc, get = counter()
inc(); inc()
eq(get(), 2)                  -- two closures share one variable
local inc2 = counter()
eq(inc2(), 1); eq(get(), 2)   -- each call makes a new variable
local function level1()
  local v = 1
  return function()
    local w = 10
    return function() v = v + 1; w = w + 1; return v + w end
  end
end
local l3 = level1()()
eq(l3(), 13); eq(l3(), 15)
local g1, g2
do
  local shared = 5
  g1 = function() shared = shared * 2; return shared end
  g2 = function() return shared end
end
eq(g1(), 10); eq(g2(), 10)
local function adder(k) return function(v) return v + k end end
eq(adder(3)(4), 7)
local acc = {}
for i = 1, 3 do
  local up = i
  acc[i] = function(d) up = up + d; return up end
end
eq(acc[1](10), 11); eq(acc[2](10), 12); eq(acc[1](1), 12)

-- Methods and the different ways to define
local obj = {v = 1, sub = {inner = {}}}
function obj:add(d) self.v = self.v + d; return self end
function obj.plain(d) return d * 2 end
function obj.sub.inner.deep() return "deep" end
function obj.sub.inner:me() return self end
eq(obj:add(2):add(3).v, 6); eq(obj.add(obj, 1).v, 7); eq(obj.plain(4), 8)
eq(obj.sub.inner.deep(), "deep"); eq(obj.sub.inner:me(), obj.sub.inner)
local function id(v) return v end
eq(id"str", "str"); eq(id[[long]], "long"); eq(#id{1, 2}, 2)
eq(("x"):rep(3), "xxx"); eq(#("abc"):upper(), 3)
local s = "abc"
eq(s:len(), 3); eq(s.len, string.len)

-- pcall
eq(count(pcall(function() return 1, 2, 3 end)), 4)
local ok, v1, v2 = pcall(function(p1, p2) return p1 + p2, p1 * p2 end, 3, 4)
eq(ok, true); eq(v1, 7); eq(v2, 12)
local msg
ok, msg = pcall(function() error("boom") end)
eq(ok, false); has(msg, "functions.lua:"); has(msg, ": boom")
ok, msg = pcall(error, {code = 42})
eq(ok, false); eq(msg.code, 42)
ok, msg = pcall(error)
eq(ok, false); eq(msg, nil)
ok, msg = pcall(error, "plain", 0)
eq(msg, "plain")
ok, msg = pcall(function() local q = nil; return q.field end)
has(msg, "attempt to index a nil value (key 'field')")
ok, msg = pcall(function() local q = nil; q.field = 1 end)
has(msg, "attempt to index a nil value (key 'field')")
ok, msg = pcall(function() undefined_function() end)
has(msg, "attempt to call a nil value")
ok, msg = pcall(function() return ("x")() end)
has(msg, "attempt to call a string value")
ok, msg = pcall(nil)
eq(ok, false); has(msg, "attempt to call a nil value")
eq(count(pcall(pcall)), 2)
local o1, o2, o3 = pcall(pcall, error, "inner")
eq(o1, true); eq(o2, false); has(o3, "inner")
o1, o2, o3 = pcall(pcall, function() return "fine" end)
eq(o1, true); eq(o2, true); eq(o3, "fine")
eq(count(pcall(pcall, pcall, function() return 1, 2 end)), 5)
ok = pcall(function() end)
eq(ok, true)
-- Nested pcall: the error is passed outward
ok, msg = pcall(function()
  local iok, imsg = pcall(function() error("inner", 0) end)
  eq(iok, false); eq(imsg, "inner")
  error("outer", 0)
end)
eq(ok, false); eq(msg, "outer")
-- The level of error
local function lvl2() error("L2", 2) end
ok, msg = pcall(function()
  lvl2()      -- the line number of this line must appear in the message
end)
has(msg, ": L2")
-- assert
eq(count(assert(1, 2, 3)), 3)
ok, msg = pcall(assert, false, "custom")
eq(msg, "custom")
ok, msg = pcall(assert, nil)
has(msg, "assertion failed!")
ok, msg = pcall(assert, false, {1})
eq(type(msg), "table")
-- After an error, the values captured by closures are still there
local keep
pcall(function()
  local inner = "kept"
  keep = function() return inner end
  error("x")
end)
eq(keep(), "kept")
-- Recursion too deep: pcall can catch it, and the interpreter works as usual afterwards
local function inf(k) return inf(k + 1) + 1 end
ok, msg = pcall(inf, 1)
eq(ok, false); has(msg, "stack overflow")
eq(fact(5), 120)
local depth = 0
local function nest() depth = depth + 1; local o, m = pcall(nest); return o end
nest()
eq(depth > 50, true)
-- Use of pcall results in different places
eq(#{pcall(function() return 1, 2 end)}, 3)
eq((pcall(error)), false)
local function wrap() return pcall(function() return "w" end) end
ok, msg = wrap()
eq(msg, "w")
if pcall(error) then error("should be false") end

-- load
eq(load("return 1 + 1")(), 2)
eq(load("local a = ...; return a * 2")(21), 42)
eq(count(load("return ...")(1, 2, 3)), 3)
local lf, lerr = load("x = = 1")
eq(lf, nil); has(lerr, "(load):1:"); has(lerr, "unexpected symbol near '='")
lf, lerr = load("return 1", "mychunk")
eq(lf(), 1)
lf, lerr = load("error('in chunk')", "named")
ok, msg = pcall(lf)
has(msg, "named:1: in chunk")
load("loaded_global = 99")()
eq(loaded_global, 99)

-- Types
eq(type(print), "function"); eq(type(f), "function"); eq(type(nil), "nil"); eq(type({}), "table")
eq(type("s"), "string"); eq(type(1), "number"); eq(type(1.5), "number"); eq(type(true), "boolean")
has(tostring(print), "function"); has(tostring(f), "function: "); has(tostring({}), "table: ")
eq(_G.print, print); eq(_G._G, _G)
some_global = 5
eq(_G.some_global, 5); eq(_G["some_global"], 5)
_G.other_global = 6
eq(other_global, 6)

-- Calls when the value stack is almost full: every stack depth must give a result or a "stack overflow" error, never a write past the stack.
-- (A function with many parameters that pushes many nil values found a bad limit check.)
do
  local function many(p0, p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23, p24, p25, p26, p27, p28, p29, p30, p31, p32, p33, p34, p35, p36, p37, p38, p39, p40, p41, p42, p43, p44, p45, p46, p47, p48, p49, p50, p51, p52, p53, p54, p55, p56, p57, p58, p59, p60, p61, p62, p63, p64, p65, p66, p67, p68, p69, p70, p71, p72, p73, p74, p75, p76, p77, p78, p79, p80, p81, p82, p83, p84, p85, p86, p87, p88, p89, p90, p91, p92, p93, p94, p95, p96, p97, p98, p99, p100, p101, p102, p103, p104, p105, p106, p107, p108, p109, p110, p111, p112, p113, p114, p115, p116, p117, p118, p119, p120, p121, p122, p123, p124, p125, p126, p127, p128, p129, p130, p131, p132, p133, p134, p135, p136, p137, p138, p139, p140, p141, p142, p143, p144, p145, p146, p147, p148, p149, p150, p151, p152, p153, p154, p155, p156, p157, p158, p159, p160, p161, p162, p163, p164, p165, p166, p167, p168, p169, p170, p171, p172, p173, p174, p175, p176, p177, p178, p179, p180, p181, p182, p183, p184, p185, p186, p187, p188, p189) return nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil, nil end
  local function pad(depth, ...)
    local l0, l1, l2, l3, l4, l5, l6, l7, l8, l9, l10, l11, l12, l13, l14, l15, l16, l17, l18, l19, l20, l21, l22, l23, l24, l25, l26, l27, l28, l29, l30, l31, l32, l33, l34, l35, l36, l37, l38, l39, l40, l41, l42, l43, l44, l45, l46, l47, l48, l49, l50, l51, l52, l53, l54, l55, l56, l57, l58, l59, l60, l61, l62, l63, l64, l65, l66, l67, l68, l69, l70, l71, l72, l73, l74, l75, l76, l77, l78, l79, l80, l81, l82, l83, l84, l85, l86, l87, l88, l89, l90, l91, l92, l93, l94, l95, l96, l97, l98, l99, l100, l101, l102, l103, l104, l105, l106, l107, l108, l109, l110, l111, l112, l113, l114, l115, l116, l117, l118, l119, l120, l121, l122, l123, l124, l125, l126, l127, l128, l129, l130, l131, l132, l133, l134, l135, l136, l137, l138, l139, l140, l141, l142, l143, l144, l145, l146, l147, l148, l149
    if depth > 0 then return pad(depth - 1, ...) end
    return pcall(many)
  end
  local function va(depth, ...)
    local l0, l1, l2, l3, l4, l5, l6, l7, l8, l9, l10, l11, l12, l13, l14, l15, l16, l17, l18, l19, l20, l21, l22, l23, l24, l25, l26, l27, l28, l29, l30, l31, l32, l33, l34, l35, l36, l37, l38, l39, l40, l41, l42, l43, l44, l45, l46, l47, l48, l49, l50, l51, l52, l53, l54, l55, l56, l57, l58, l59, l60, l61, l62, l63, l64, l65, l66, l67, l68, l69, l70, l71, l72, l73, l74, l75, l76, l77, l78, l79, l80, l81, l82, l83, l84, l85, l86, l87, l88, l89, l90, l91, l92, l93, l94, l95, l96, l97, l98, l99, l100, l101, l102, l103, l104, l105, l106, l107, l108, l109, l110, l111, l112, l113, l114, l115, l116, l117, l118, l119, l120, l121, l122, l123, l124, l125, l126, l127, l128, l129, l130, l131, l132, l133, l134, l135, l136, l137, l138, l139, l140, l141, l142, l143, l144, l145, l146, l147, l148, l149
    if depth > 0 then return va(depth - 1, ...) end
    local a, b, c = ...
    return select("#", ...), {...}, table.unpack({...})
  end
  local args, good, bad = {}, 0, 0
  for i = 1, 240 do args[i] = i end
  for depth = 0, 14 do
    for k = 0, 240, 3 do
      local ok, r1, r2 = pcall(pad, depth, table.unpack(args, 1, k))
      if ok and r1 then good = good + 1 else
        bad = bad + 1
        if not string.find(tostring(ok and r2 or r1), "stack overflow", 1, true) then error("unexpected: " .. tostring(ok and r2 or r1)) end
      end
      ok, r1 = pcall(va, depth, table.unpack(args, 1, k))
      if ok then eq(r1, k) else
        if not string.find(tostring(r1), "stack overflow", 1, true) then error("unexpected: " .. tostring(r1)) end
      end
    end
  end
  eq(good > 0, true); eq(bad > 0, true)
  eq(select("#", many()), 250)
end

print("functions ok", n)
