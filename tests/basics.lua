-- Numbers, operators, precedence, literals, conversions
local n = 0
local function eq(a, b)
  n = n + 1
  if a ~= b then error("check " .. n .. ": got " .. tostring(a) .. ", want " .. tostring(b), 2) end
end
local function ts(a, s) eq(tostring(a), s) end
local function fails(f, text)
  n = n + 1
  local ok, msg = pcall(f)
  if ok then error("check " .. n .. ": no error", 2) end
  if not string.find(tostring(msg), text, 1, true) then error("check " .. n .. ": got '" .. tostring(msg) .. "'", 2) end
end

-- Integers and floats
eq(1 + 2, 3); eq(math.type(1 + 2), "integer")
ts(1 + 2.0, "3.0"); eq(math.type(1 + 2.0), "float")
ts(10 / 2, "5.0"); ts(7 / 2, "3.5")
eq(7 // 2, 3); eq(-7 // 2, -4); eq(7 // -2, -4); eq(-7 // -2, 3)
eq(7 % 3, 1); eq(-7 % 3, 2); eq(7 % -3, -2); eq(-7 % -3, -1)
ts(7.5 // 2, "3.0"); ts(-7.5 % 2, "0.5"); ts(7 // 2.0, "3.0")
ts(2 ^ 2, "4.0"); ts(2 ^ 0.5 * 2 ^ 0.5, "2.0"); ts(2 ^ -1, "0.5")
eq(5 // 0.0, math.huge); eq(-5 // 0.0, -math.huge)
eq(math.maxinteger + 1, math.mininteger)
eq(math.maxinteger * 2, -2)
eq(math.mininteger // -1, math.mininteger); eq(math.mininteger % -1, 0)
eq(-math.mininteger, math.mininteger)
fails(function() return 1 // 0 end, "attempt to perform 'n//0'")
fails(function() return 1 % 0 end, "attempt to perform 'n%0'")
fails(function() return 1 + {} end, "attempt to perform arithmetic on a table value")
fails(function() return "10" + 1 end, "attempt to perform arithmetic on a string value")
fails(function() return -{} end, "attempt to perform arithmetic on a table value")
fails(function() return #5 end, "attempt to get length of a number value")

-- Bitwise operators
eq(3 | 4, 7); eq(7 & 2, 2); eq(5 ~ 1, 4); eq(~0, -1); eq(~5, -6)
eq(1 << 4, 16); eq(256 >> 4, 16); eq(1 << 63, math.mininteger); eq(1 << 64, 0)
eq(-1 >> 1, math.maxinteger); eq(1 << -1, 0); eq(2 >> -1, 4)
eq(2.0 | 1, 3); eq(0xff & 0x0f, 15)
fails(function() return 2.5 | 1 end, "number has no integer representation")
fails(function() return "a" | 1 end, "attempt to perform bitwise operation on a string value")

-- Comparison
eq(1 == 1.0, true); eq(1 < 1.5, true); eq(2 > 1.5, true); eq(1 <= 1.0, true)
eq("a" < "b", true); eq("a" < "ab", true); eq("b" > "ab", true); eq("" < "a", true); eq("a" <= "a", true)
eq(math.maxinteger < math.huge, true); eq(math.mininteger > -math.huge, true)
eq(math.maxinteger < 2 ^ 63, true); eq(math.maxinteger + 0.0 == 2 ^ 63, true)
eq((1 << 53) + 1 == 2 ^ 53, false); eq((1 << 53) + 1 > 2 ^ 53, true); eq(2 ^ 53 < (1 << 53) + 1, true)
eq(0 / 0 == 0 / 0, false); eq(1 < 0 / 0, false); eq(1 >= 0 / 0, false)
eq(1 == "1", false); eq(nil == false, false); eq({} == {}, false)
fails(function() return 1 < "2" end, "attempt to compare number with string")
fails(function() return {} < {} end, "attempt to compare two table values")
fails(function() return nil < 1 end, "attempt to compare nil with number")

-- Logic
eq(not nil, true); eq(not 0, false); eq(not "", false)
eq(nil or "x", "x"); eq(false and error("no"), false); eq(1 and 2, 2); eq(nil and 1, nil)
eq(false or nil, nil); eq(nil or false, false); eq(1 or error("no"), 1)
eq(nil and nil or 3, 3); eq(1 and nil or 3, 3); eq(false == false and 5 or 6, 5)

-- Precedence and associativity
eq(2 + 3 * 4, 14); eq((2 + 3) * 4, 20); ts(2 ^ 3 ^ 2, "512.0"); ts(-2 ^ 2, "-4.0")
eq(not 1 == 2, false); eq(1 .. 2, "12"); eq("a" .. "b" .. "c", "abc")
eq(2 * 3 % 4, 2); eq(1 + 2 << 1, 6); eq(1 | 2 & 3, 3); eq(5 > 3 == true, true)
eq(#"abc" + 1, 4); eq(- -2, 2); eq(1 .. 2 + 3, "15"); eq(2 - 1 - 1, 0); eq(8 // 2 // 2, 2)
eq(1 < 2 and 2 < 3, true); eq("x" .. 1 + 1, "x2"); eq(~1 + 1, -1); eq(6 & 3 << 1, 6)

-- Conversion to text
ts(1e15, "1e+15"); ts(2 ^ 53, "9.007199254741e+15"); ts(0.1, "0.1"); ts(1 / 3, "0.33333333333333")
ts(100 // 1.0, "100.0"); ts(-0.0, "-0.0"); ts(math.huge, "inf"); ts(-math.huge, "-inf")
ts(1e100, "1e+100"); ts(255, "255"); ts(-12, "-12"); ts(math.mininteger, "-9223372036854775808")
ts(123456789012.0, "123456789012.0"); ts(nil, "nil"); ts(true, "true"); ts(false, "false")
eq(10 .. "", "10"); eq(1.5 .. "", "1.5"); eq(2 ^ 63 .. "", "9.2233720368548e+18")
fails(function() return "a" .. {} end, "attempt to concatenate a table value")
fails(function() return nil .. "a" end, "attempt to concatenate a nil value")

-- Conversion from text to number
eq(tonumber("10"), 10); eq(math.type(tonumber("10")), "integer"); ts(tonumber("10.0"), "10.0")
eq(tonumber("0x10"), 16); eq(tonumber(" 12 "), 12); ts(tonumber("1e2"), "100.0")
eq(tonumber("abc"), nil); eq(tonumber(""), nil); eq(tonumber("0x"), nil); eq(tonumber("1 2"), nil)
eq(tonumber("10", 2), 2); eq(tonumber("ff", 16), 255); eq(tonumber("z", 36), 35); eq(tonumber("8", 8), nil)
eq(tonumber("-ff", 16), -255); eq(tonumber(nil), nil); eq(tonumber({}), nil); eq(tonumber(5), 5)
eq(tonumber("9223372036854775807"), math.maxinteger); ts(tonumber("9223372036854775808"), "9.2233720368548e+18")
eq(tonumber("-9223372036854775808"), math.mininteger)
eq(tonumber(".5"), 0.5); ts(tonumber("5."), "5.0"); eq(tonumber("inf"), nil); eq(tonumber("nan"), nil)
eq(tonumber("-0x10"), -16); eq(tonumber("1e"), nil); eq(tonumber("0x1p4"), 16.0); eq(tonumber("- 1"), nil)

-- Literals
eq(0xff, 255); ts(1e2, "100.0"); eq(3, 3.0); eq(0x7fffffffffffffff, math.maxinteger)
eq(0xffffffffffffffff, -1); ts(9223372036854775808, "9.2233720368548e+18"); eq(.5, 0.5); ts(3., "3.0")
eq(0XA, 10); ts(1E1, "10.0"); ts(0x.8, "0.5")

-- String literals and comments
eq("\65\066\x43\u{48}", "ABCH"); eq(#"\u{4e2d}", 3); eq("a\z
       b", "ab")
eq('it\'s', "it's"); eq("tab\there", "tab" .. string.char(9) .. "here"); eq(#"\0\0", 2)
eq([[
first]], "first"); eq([==[a]]b]==], "a]]b"); eq(#[[

x]], 2)
eq("line1\
line2", "line1\nline2")
--[[ multi-line
comment ]] eq(1, 1)
--[==[ another kind
]] still inside the comment ]==] eq(2, 2)
-- single-line comment eq(1, 2)

-- math library
eq(math.floor(3.7), 3); eq(math.type(math.floor(3.7)), "integer"); eq(math.floor(-3.7), -4); eq(math.ceil(3.2), 4)
eq(math.floor(5), 5); ts(math.floor(1e100), "1e+100"); eq(math.abs(-3), 3); ts(math.abs(-3.5), "3.5")
eq(math.max(1, 5, 3), 5); eq(math.min(1, 5, -3), -3); ts(math.max(1, 2.5), "2.5"); ts(math.sqrt(16), "4.0")
eq(math.tointeger(3.0), 3); eq(math.tointeger(3.5), nil); eq(math.tointeger("3"), nil)
eq(math.type(1), "integer"); eq(math.type(1.0), "float"); eq(math.type("1"), nil)
eq(math.pi > 3.14 and math.pi < 3.15, true); ts(math.fmod(7, 3), "1.0"); ts(math.fmod(-7, 3), "-1.0")
ts(math.log(8, 2), "3.0"); ts(math.log(100, 10), "2.0"); ts(math.exp(0), "1.0"); ts(math.sin(0), "0.0")
math.randomseed(42)
for _ = 1, 200 do
  local r = math.random(3, 7); assert(r >= 3 and r <= 7 and math.type(r) == "integer")
  local f = math.random(); assert(f >= 0 and f < 1)
  assert(math.random(5) >= 1)
end
fails(function() return math.random(2, 1) end, "interval is empty")
fails(function() return math.floor("x") end, "number expected")

-- float modulo: the result has the sign of the divisor
eq(-5.0 % -3.0, -2.0); eq(-1.0 % -2.0, -1.0); eq(5.0 % -3.0, -1.0); eq(-5.0 % 3.0, 1.0); eq(5.5 % 2.0, 1.5)
eq(6.0 % -3.0, 0.0); eq(-6.0 % 3.0, 0.0); eq(5.0 % math.huge, 5.0); eq(-5.0 % math.huge, math.huge); eq(5.0 % -math.huge, -math.huge)
eq(-5 % -3, -2); eq(5 % -3, -1); eq(-5 % 3, 1); eq(-5.5 % -2, -1.5)

print("basics ok", n)
