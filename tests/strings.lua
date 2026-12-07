-- Strings and the string library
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

local s = "hello world"
eq(#s, 11); eq(s:len(), 11); eq(string.len(""), 0)
eq(s:sub(1, 5), "hello"); eq(s:sub(7), "world"); eq(s:sub(-5), "world"); eq(s:sub(-5, -3), "wor")
eq(s:sub(0), s); eq(s:sub(5, 2), ""); eq(s:sub(20), ""); eq(s:sub(-100, 2), "he"); eq(s:sub(3, 100), "llo world")
eq(s:sub(2, 2), "e"); eq(s:sub(12), ""); eq(s:sub(11), "d"); eq(("x"):sub(1, 1), "x")
eq(s:upper(), "HELLO WORLD"); eq(("MiXeD 123"):lower(), "mixed 123"); eq(("abc"):reverse(), "cba"); eq((""):reverse(), "")
eq(("ab"):rep(3), "ababab"); eq(("x"):rep(3, ","), "x,x,x"); eq(("x"):rep(0), ""); eq(("x"):rep(-1), ""); eq((""):rep(100), "")
eq(("x"):rep(1, "sep"), "x")
eq(("A"):byte(), 65); eq(s:byte(-1), 100); eq(select("#", s:byte(1, -1)), 11); eq(select("#", s:byte(20)), 0)
local b1, b2, b3 = ("abc"):byte(1, 3)
eq(b1 + b2 + b3, 294)
eq(string.char(72, 105), "Hi"); eq(string.char(), ""); eq(#string.char(0, 255), 2)
fails(function() return string.char(256) end, "out of range")
fails(function() return ("x"):rep(1e10) end, "too large")
fails(function() return string.len(5) end, "string expected, got number")
fails(function() return ("x"):sub("a") end, "number expected, got string")
fails(function() return ("x"):nosuch() end, "attempt to call a nil value")

-- Strings that contain 0
local z = "a\0b"
eq(#z, 3); eq(z:byte(2), 0); eq(z == "a\0b", true); eq(z == "a\0c", false); eq(#(z .. z), 6); eq(z:sub(3), "b")
eq(("a\0b"):upper(), "A\0B"); eq(#string.format("%s", z), 3)
local tk = {}
tk[z] = 1
eq(tk["a\0b"], 1); eq(tk["a"], nil)

-- Multi-byte
eq(#"中文", 6); eq(("中"):byte(1), 228); eq("中" .. "文", "中文")

-- Concatenation
local acc = ""
for i = 1, 1000 do acc = acc .. "x" end
eq(#acc, 1000)
local parts = {}
for i = 1, 1000 do parts[i] = tostring(i) end
eq(#table.concat(parts), 2893)
eq("a" .. "b" .. "c" .. "d" .. "e" .. "f" .. "g" .. "h" .. "i" .. "j" .. "k" .. "l" .. "m" .. "n" .. "o" .. "p", "abcdefghijklmnop")
eq(1 .. "", "1"); eq(-1.5 .. "|" .. 2, "-1.5|2")
local long = ("0123456789"):rep(1000)
eq(#long, 10000); eq(long:sub(9991), "0123456789"); eq(long == ("0123456789"):rep(1000), true)
eq(long == ("0123456789"):rep(999) .. "0123456780", false)

-- find (plain text case; patterns are tested in patterns.lua)
eq(s:find("o w", 1, true), 5); eq(select(2, s:find("o w", 1, true)), 7)
eq(s:find("l"), 3); eq(s:find("l", 5), 10); eq(s:find("xyz"), nil); eq(s:find(""), 1); eq(s:find("", 12), 12); eq(s:find("", 13), nil)
eq(s:find("world", -5), 7); eq(s:find("hello", 2), nil); eq(("a.b"):find(".", 1, true), 2); eq(("a+b"):find("+", 1, true), 2)
eq(s:find("l+"), 3); eq(select(2, s:find("l+")), 4)

-- format
eq(string.format("%d", 42), "42"); eq(string.format("%5d|", 42), "   42|"); eq(string.format("%-5d|", 42), "42   |")
eq(string.format("%05d", 42), "00042"); eq(string.format("%+d", 42), "+42"); eq(string.format("%d", -7), "-7")
eq(string.format("%x", 255), "ff"); eq(string.format("%X", 255), "FF"); eq(string.format("%o", 8), "10")
eq(string.format("%08x", 0xbeef), "0000beef"); eq(string.format("%x", -1), "ffffffffffffffff"); eq(string.format("%#x", 255), "0xff")
eq(string.format("%c%c", 72, 105), "Hi"); eq(string.format("%s", "str"), "str"); eq(string.format("%10s|", "ab"), "        ab|")
eq(string.format("%-10s|", "ab"), "ab        |"); eq(string.format("%.3s", "abcdef"), "abc"); eq(string.format("%5.1s|", "abc"), "    a|")
eq(string.format("%%"), "%"); eq(string.format("100%% of %d", 5), "100% of 5")
eq(string.format("%5.2f", 3.14159), " 3.14"); eq(string.format("%.0f", 2.5), "2"); eq(string.format("%f", 1), "1.000000")
eq(string.format("%e", 12345.678), "1.234568e+04"); eq(string.format("%g", 0.0001), "0.0001"); eq(string.format("%g", 1e20), "1e+20")
eq(string.format("%.3f", 1 / 3), "0.333"); eq(string.format("%10.3f|", -1.5), "    -1.500|"); eq(string.format("%g", 100), "100")
eq(string.format("%d", 3.0), "3"); eq(string.format("%s %s %s", nil, true, 1.5), "nil true 1.5")
eq(string.format("%s", 12), "12"); eq(string.format("%d items", math.maxinteger), "9223372036854775807 items")
eq(string.format("%q", 'a"b'), '"a\\"b"'); eq(string.format("%q", "l1\nl2"), '"l1\\nl2"'); eq(string.format("%q", "\0"), '"\\000"')
eq(string.format("[%s]", ("x"):rep(600)), "[" .. ("x"):rep(600) .. "]")
eq(string.format("no directives"), "no directives"); eq(string.format(""), "")
eq(("%d-%d"):format(1, 2), "1-2")
fails(function() return string.format("%d", 3.5) end, "number has no integer representation")
fails(function() return string.format("%d", "x") end, "number expected, got string")
fails(function() return string.format("%d") end, "no value")
fails(function() return string.format("%y", 1) end, "invalid conversion")
fails(function() return string.format("%") end, "invalid conversion")
eq(string.find(string.format("%s", {}), "table: ", 1, true), 1)

-- tostring / comparison
eq(tostring("s"), "s"); eq(tostring(12), "12"); eq(tostring(1.0), "1.0"); eq(tostring(-0.5), "-0.5")
eq("a" < "b", true); eq("abc" < "abd", true); eq("Z" < "a", true); eq("a\0a" < "a\0b", true); eq("" == "", true)
eq(("x"):len(), 1); eq(("abc").len, string.len); eq(("abc")[1], nil); eq(("abc").nosuch, nil)

-- format: many leading zeros must not overflow the conversion buffer; the width and the precision have at most 2 digits
fails(function() return string.format("%00000000000000000000000000d", 1) end, "invalid conversion")
fails(function() return string.format("%.00000000000000000000000000d", 1) end, "invalid conversion")
fails(function() return string.format("%100d", 1) end, "invalid conversion")
fails(function() return string.format("%.100f", 1) end, "invalid conversion")
eq(string.format("%05d|%-5d|%5.2f|%.3s|%+.0f", 42, 42, 3.14159, "abcdef", 2.5), "00042|42   | 3.14|abc|+2")
eq(#string.format("%99d", 1), 99); eq(#string.format("%.99f", 1), 101); eq(string.format("%-+05d", 7), "+7   ")
-- rep: an empty result returns immediately, also for a very large count
eq(string.rep("", math.maxinteger), ""); eq(string.rep("", math.maxinteger, ""), ""); eq(string.rep("", 3, "x"), "xx")
eq(string.rep("ab", 3, "-"), "ab-ab-ab"); eq(string.rep("ab", 0), ""); eq(string.rep("ab", -5, "x"), "")

print("strings ok", n)
