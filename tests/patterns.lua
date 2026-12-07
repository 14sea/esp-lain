-- String patterns: find / match / gmatch / gsub (Lua 5.4 manual, section 6.4.1)
-- The expected values come from the semantics in the manual. Those that are the same as in Lua were checked on the texlua (Lua 5.3) of this machine.
-- Sal's own parts (gmatch state table and start position, step limit, error message format) have nothing to compare with.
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
-- Join all results into one string, so one comparison is enough
local function j(...)
  local t = table.pack(...)
  for i = 1, t.n do t[i] = tostring(t[i]) end
  return table.concat(t, "|")
end

local s = "hello world"

-- find: indexes, captures, plain text
eq(j(s:find("wor")), "7|9"); eq(j(s:find("o w")), "5|7"); eq(j(s:find("l+")), "3|4"); eq(j(s:find("xyz")), "nil")
eq(j(s:find("(o)(%s)")), "5|6|o| "); eq(j(s:find("()ll()")), "3|4|3|5"); eq(j(s:find("o", 6)), "8|8")
eq(j(s:find("")), "1|0"); eq(j(s:find("", 12)), "12|11"); eq(j(s:find("", 13)), "nil"); eq(j(s:find("x*", 12)), "12|11")
eq(j(("a.b"):find(".")), "1|1"); eq(j(("a.b"):find(".", 1, true)), "2|2"); eq(j(("a.b"):find("%.")), "2|2")
eq(j(("a+b"):find("+", 1, true)), "2|2"); eq(j(("a%b"):find("%", 1, true)), "2|2"); eq(j(("a(b"):find("(", 1, true)), "2|2")
eq(j(("a[b"):find("[b", 1, true)), "2|3"); eq(j(("abc"):find("b", 1, false)), "2|2"); eq(j(("abc"):find("b", 1, nil)), "2|2")
eq(j(("a.b"):find("a.b", 1, true)), "1|3"); eq(j(("axb"):find("a.b", 1, true)), "nil"); eq(j(("axb"):find("a.b")), "1|3")
eq(j(("x)y"):find(")")), "2|2")                 -- a single ) is not a special character, find searches it as plain text
eq(j(("aXbXc"):find("X", 3, true)), "4|4"); eq(j(("aab"):find("ab", 1, true)), "2|3"); eq(j(("abab"):find("abc", 1, true)), "nil")
eq(j(("abc"):find("abcd")), "nil"); eq(j(("abc"):find("abc")), "1|3"); eq(j(("abc"):find("c", 3)), "3|3")

-- Start position
eq(j(s:find("l", -2)), "10|10"); eq(j(s:find("h", -100)), "1|1"); eq(j(s:find("l", 0)), "3|3"); eq(j(s:find("h", 2)), "nil")
eq(("hello hello"):match("()hello", 2), 7); eq(("hello"):match("l+", -2), "l"); eq(("hello"):match("^l", 3), "l")
eq(("hello"):match("^l", 2), nil); eq(("hello"):match(".", 6), nil); eq(("hello"):match("", 6), ""); eq(("hello"):match("", 7), nil)
eq(("hello"):match("x*", 100), nil); eq(("hello"):match(".", -100), "h"); eq(("hello"):match(".", -1), "o")
eq(j(("hello"):find("^l", 3)), "3|3"); eq(j(("hello"):find("^", 4)), "4|3")

-- Each character class and its complement: count the matches in all 256 bytes
local all = {}
for i = 0, 255 do all[i + 1] = string.char(i) end
all = table.concat(all)
eq(#all, 256)
local function count(p) return (select(2, all:gsub(p, ""))) end
eq(count("."), 256)
eq(count("%a"), 52); eq(count("%A"), 204)
eq(count("%c"), 33); eq(count("%C"), 223)
eq(count("%d"), 10); eq(count("%D"), 246)
eq(count("%g"), 94); eq(count("%G"), 162)
eq(count("%l"), 26); eq(count("%L"), 230)
eq(count("%p"), 32); eq(count("%P"), 224)
eq(count("%s"), 6); eq(count("%S"), 250)
eq(count("%u"), 26); eq(count("%U"), 230)
eq(count("%w"), 62); eq(count("%W"), 194)
eq(count("%x"), 22); eq(count("%X"), 234)
eq(all:match("%a+"), "ABCDEFGHIJKLMNOPQRSTUVWXYZ"); eq(all:match("%l+"), "abcdefghijklmnopqrstuvwxyz"); eq(all:match("%d+"), "0123456789")
eq(all:match("%s+"), "\t\n\v\f\r"); eq(all:match("%x+"), "0123456789"); eq(all:match("%p+"), "!\"#$%&'()*+,-./")
eq(all:match("%u+%p+%l+"), "ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz")
eq(("\127"):match("%c"), "\127"); eq((" "):match("%g"), nil); eq(("~"):match("%g"), "~"); eq(("\128\255"):match("%w"), nil)
eq(("é"):match("%A+"), "é"); eq(("_"):match("%w"), nil); eq(("_"):match("%p"), "_"); eq(("G"):match("%x"), nil)
-- % followed by a non-alphanumeric character: the character itself
eq(("50%"):match("%d+%%"), "50%"); eq(("a]b"):match("%]"), "]"); eq(("a-b"):match("a%-b"), "a-b"); eq(("a*b"):match("a%*b"), "a*b")
eq(("a+b"):match("a%+b"), "a+b"); eq(("a?b"):match("a%?b"), "a?b"); eq(("(x)"):match("%((.)%)"), "x"); eq(("^x$"):match("%^x%$"), "^x$")
eq(("a b"):match("a% b"), "a b"); eq(("[[x]]"):match("%[%[(.-)%]%]"), "x"); eq(("a.b"):match("a%.b"), "a.b"); eq(("axb"):match("a%.b"), nil)

-- Sets and ranges
eq(("hello123"):match("[a-z]+"), "hello"); eq(("hello123"):match("[0-9]+"), "123"); eq(("hello123"):match("[^a-z]+"), "123")
eq(("a]b"):match("[]]"), "]"); eq(("a]b"):match("[^]]+"), "a"); eq(("a]b"):match("[]a]+"), "a]"); eq(("a]b"):match("[%]b]+"), "]b")
eq(("a-b"):match("[-]"), "-"); eq(("a-b"):match("[a-]+"), "a-"); eq(("a-b"):match("[-a]+"), "a-"); eq(("a-b"):match("[%-b]+"), "-b")
eq(("a-c"):match("[^-]+"), "a"); eq(("abc-"):match("[a-c-]+"), "abc-"); eq(("b"):match("[a%-c]"), nil); eq(("-"):match("[a%-c]"), "-")
eq(("x^y"):match("[y^]+"), "^y"); eq(("x^y"):match("[%^x]+"), "x^"); eq(("^"):match("[^^]"), nil); eq(("a^"):match("[^^]"), "a")
eq(("abc123_ "):match("[%w_]+"), "abc123_"); eq(("abc 123"):match("[%a%s]+"), "abc "); eq(("abc1"):match("[%D]+"), "abc")
eq(("3.14 "):match("[%d.]+"), "3.14"); eq(("a%b"):match("[%%]"), "%"); eq(("a.b"):match("[.]"), "."); eq(("a$b"):match("[$]"), "$")
eq(("a(b"):match("[(]"), "("); eq(("a[b"):match("[[]"), "["); eq(("a*"):match("[*+?]"), "*"); eq(("0x1F"):match("^0[xX]([%da-fA-F]+)$"), "1F")
eq(count("[a-cx-z]"), 6); eq(count("[^a-c]"), 253); eq(count("[%a%d]"), 62); eq(count("[^%s%w]"), 188); eq(count("[\0-\31]"), 32)
eq(count("[z-a]"), 0); eq(count("[a-a]"), 1); eq(count("[]-a]"), 5); eq(count("[^\0-\254]"), 1); eq(count("[%A%a]"), 256)
eq(count("[!-%]"), 5); eq(count("[a-%]"), 0)       -- the right end of a range is literal; % is no escape here (the manual says this form is undefined)
eq(count("[^%A%a]"), 0); eq(count("[a-]"), 2); eq(count("[%a-]"), 53); eq(count("[\128-\255]"), 128); eq(count("[%]]"), 1)

-- Quantifiers
eq(("aaab"):match("a*"), "aaa"); eq(("baaa"):match("a*"), ""); eq(("aaab"):match("a+"), "aaa"); eq(("baaa"):match("a+"), "aaa")
eq(("b"):match("a+"), nil); eq(("aaab"):match("a-"), ""); eq(("aaab"):match("a-b"), "aaab"); eq(("aaab"):match("^a-$"), nil)
eq(("<a><b>"):match("<.->"), "<a>"); eq(("<a><b>"):match("<.*>"), "<a><b>"); eq(("<a><b>"):match("<.+>"), "<a><b>")
eq(("color"):match("colou?r"), "color"); eq(("colour"):match("colou?r"), "colour"); eq(("colouur"):match("colou?r"), nil)
eq(("ab"):match("a?b"), "ab"); eq(("b"):match("a?b"), "b"); eq(("aab"):match("^a?b"), nil); eq(("a"):match("a?a"), "a")
eq(("aaa"):match("a*a"), "aaa"); eq(("aaa"):match("a+a+a+"), "aaa"); eq(("aa"):match("a+a+a+"), nil); eq(("aaa"):match("^a-a$"), "aaa")
eq(("aXb aYb"):match("a.-b"), "aXb"); eq(("aXb aYb"):match("a.-b$"), "aXb aYb"); eq(("aXb aYb"):match("a.*b"), "aXb aYb")
eq(("abc"):match(".-"), ""); eq(("abc"):match(".-$"), "abc"); eq(("abc"):match(".*"), "abc"); eq(("abc"):match(".+c"), "abc")
eq(("  trim me  "):match("^%s*(.-)%s*$"), "trim me"); eq(("x"):match("x*$"), "x"); eq(("abc"):match("[a-c]*"), "abc")
eq(("abc123"):match("%a+%d-"), "abc"); eq(("abc123"):match("%a+%d-$"), "abc123"); eq(("abcd"):match("[ab]+[^d]?"), "abc")
eq(j(("aaa"):find("a-", 2)), "2|1"); eq(j(("aaa"):find("a?", 2)), "2|2"); eq(j(("baaa"):find("a*")), "1|0")
eq(j(("key = value"):match("^(%w+)%s*=%s*(%w+)$")), "key|value"); eq(("a.b.c"):match("^(.-)%."), "a"); eq(("a.b.c"):match("^(.*)%."), "a.b")
eq(("-12.50"):match("^[+-]?%d+%.?%d*$"), "-12.50"); eq(("12."):match("^[+-]?%d+%.?%d*$"), "12."); eq(("1.2.3"):match("^[+-]?%d+%.?%d*$"), nil)

-- Anchors
eq(j(("hello"):find("^h")), "1|1"); eq(("hello"):find("^e"), nil); eq(j(("hello"):find("o$")), "5|5"); eq(("hello"):find("l$"), nil)
eq(j(("a^b"):find("a^b")), "1|3"); eq(j(("a$b"):find("a$b")), "1|3"); eq(j(("a$"):find("a%$")), "1|2"); eq(j(("abc"):find("$")), "4|3")
eq(j((""):find("^$")), "1|0"); eq(("x"):find("^$"), nil); eq(j(("abc"):find("^")), "1|0"); eq(("abc"):match("^abc$"), "abc")
eq(("abc"):match("^ab$"), nil); eq(("ab$"):match("b$$"), "b$"); eq(("a$a"):match("$a$"), "$a"); eq(("^^"):match("^^$"), nil)
eq(("^"):match("^^$"), "^"); eq(("aaa"):match("^(a-)$"), "aaa")

-- Captures
eq(j(("2026-12-07"):match("(%d+)-(%d+)-(%d+)")), "2026|12|07"); eq(j(("abc"):match("((a)(b(c)))")), "abc|a|bc|c")
eq(j(("hello"):match("()ll()")), "3|5"); eq(math.type((("abc"):match("()"))), "integer"); eq(j(("abc"):find("(b)()")), "2|2|b|3")
eq(j(("abc"):match("()(b?)()")), "1||1"); eq(("abc"):match("(x*)"), ""); eq(j(("abc"):match("(()b())")), "b|2|3")
eq(j(("aaab"):match("(a*)(a)b")), "aa|a"); eq(j(("abab"):match("(.-)(b)$")), "aba|b"); eq(j(("aaab"):match("(a*)(ab)")), "aa|ab")
eq(j(("xaaay"):match("x(a-)(a*)y")), "|aaa"); eq(j(("xaaay"):match("x(a-)(a?)y")), "aa|a"); eq(j(("a1b22c333"):match("(%a)(%d+)(%a)(%d-)$")), "b|22|c|333")
eq(j(("ab"):match("(a?)(a?)(b?)(b?)")), "a||b|"); eq(j(("k=v"):find("(%w)=(%w)")), "1|3|k|v"); eq(j(("abc"):match("a(.)c")), "b")
eq(j(("abc"):match("(a(b)c)$")), "abc|b"); eq(j(("abcabc"):match("(a(.-)c)$")), "abcabc|bcab"); eq(j(("ab ab"):match("(a(b)) (a(b))")), "ab|b|ab|b")
eq(select("#", ("x"):rep(32):match(("(x)"):rep(32))), 32); eq(select("#", ("x"):match(("()"):rep(32))), 32)
fails(function() return ("x"):rep(33):match(("(x)"):rep(33)) end, "too many captures")
fails(function() return ("x"):match(("()"):rep(33)) end, "too many captures")

-- Back references
eq(("hello world"):match("(l)%1"), "l"); eq(j(("say 'hi' or \"yo\""):match("([\"'])(.-)%1")), "'|hi"); eq(("abcabc"):match("^(abc)%1$"), "abc")
eq(("abcabd"):match("^(abc)%1$"), nil); eq(j(("xyxy-xy"):match("((x)(y))%1%-%2%3")), "xy|x|y"); eq(("aa"):match("(a*)%1"), "a")
eq(("abc"):match("(x*)%1b"), ""); eq(j(("abab"):find("(ab)%1")), "1|4|ab"); eq(("aXa bYc dZd"):match("%s((%a)%u%2)"), "dZd")
eq(("ab"):match("(a)%1"), nil); eq(("abcab"):match("(%a+)c%1"), "ab"); eq(("abc"):match("()%1"), nil)   -- a position capture is not a string, so a reference to it never matches

-- %b
eq(("f(a(b)c) d"):match("%b()"), "(a(b)c)"); eq(("((x)"):match("%b()"), "(x)"); eq(("(x"):match("%b()"), nil); eq((")("):match("%b()"), nil)
eq(("{a{b}}{c}"):match("%b{}"), "{a{b}}"); eq(("say 'hi' now"):match("%b''"), "'hi'"); eq(j(("a[b[c]]d"):find("%b[]")), "2|7")
eq(j(("x<<y>>z"):gsub("%b<>", "")), "xz|1"); eq(("(a)(b)"):match("^%b()$"), nil); eq(j(("(a)(b)"):match("^(%b())(%b())$")), "(a)|(b)")
eq(("f(1, g(2)) + h(3)"):match("%a(%b())"), "(1, g(2))"); eq(("()"):match("%b()"), "()"); eq(("x%y%"):match("%b%%"), "%y%")

-- %f
eq(j(("THE (quick) fox"):find("%f[%a]%a+%f[%A]")), "1|3"); eq(j(("THE (quick) fox"):find("%f[%l]%a+")), "6|10")
eq(j(s:find("%f[%w]world")), "7|11"); eq(j(("hello"):find("%f[%W]")), "6|5"); eq(j(("hello"):find("%f[%w]")), "1|0")
eq(j(s:gsub("%f[%w]%w+", string.upper)), "HELLO WORLD|2"); eq(select(2, ("one two  three"):gsub("%f[%a]", "")), 3)
eq(select(2, ("one two  three"):gsub("%f[%S]", "")), 2)       -- the position before the start counts as \0, which is in %S, so there is no boundary before the first word
eq(j(("\0a"):find("%f[%a]")), "2|1"); eq(j(("the cat"):gsub("%f[%a]", "<")), "<the <cat|2"); eq(j(("the cat"):gsub("%f[%A]", ">")), "the> cat>|2")
eq(("xfoo foo"):match("()%f[%w]foo"), 6); eq(("a1"):find("%f[%d]"), 2); eq(("11"):find("%f[%d]", 2), nil); eq(("a]"):find("%f[]]"), 2)

-- gmatch
local out = {}
for w in ("one two  three"):gmatch("%a+") do out[#out + 1] = w end
eq(table.concat(out, ","), "one,two,three")
out = {}
for k, v in ("a=1, b=2, c=3"):gmatch("(%w+)=(%w+)") do out[#out + 1] = k .. v end
eq(table.concat(out), "a1b2c3")
local function collect(str, pat, init)
  local t = {}
  for a in str:gmatch(pat, init) do t[#t + 1] = tostring(a) end
  return #t .. ":" .. table.concat(t, "|")
end
eq(collect("abc", "%w*"), "1:abc"); eq(collect("a,b,,c", "[^,]*"), "4:a|b||c"); eq(collect("abc", ""), "4:|||"); eq(collect("abc", "()"), "4:1|2|3|4")
eq(collect("abc", "x*"), "4:|||"); eq(collect("", "x*"), "1:"); eq(collect("", "."), "0:"); eq(collect("abc", "."), "3:a|b|c")
eq(collect("aaa", "^a"), "0:"); eq(collect("^a^a", "^a"), "2:^a|^a")            -- a ^ at the start is not an anchor in gmatch
eq(collect("aXbXc", "%l$"), "1:c"); eq(collect("ab12cd", "%a-%d"), "2:ab1|2"); eq(collect("x1y22", "()%d+"), "2:2|4")
eq(collect("one two three", "%a+", 5), "2:two|three"); eq(collect("one two three", "%a+", -5), "1:three"); eq(collect("one", "%a+", 4), "0:")
eq(collect("one", "%a*", 4), "1:"); eq(collect("one", "%a*", 5), "0:"); eq(collect("one", "%a+", 100), "0:"); eq(collect("one", "%a+", -100), "1:one")
out = {}
for a, b, c in ("1-2-3 4-5-6"):gmatch("(%d)-(%d)-(%d)") do out[#out + 1] = tonumber(a) + tonumber(b) + tonumber(c) end
eq(out[1] .. "," .. out[2], "6,15")
local nested = 0
for a in ("ab cd"):gmatch("%a+") do
  for b in a:gmatch(".") do nested = nested + 1 end
end
eq(nested, 4)
local first
for w in ("x y z"):gmatch("%a") do first = w break end
eq(first, "x")
-- The iterator works with the state table: with the state table you can call it by hand, without it you cannot
local f, st, ctl = ("a b"):gmatch("%a")
eq(ctl, nil); eq(type(st), "table"); eq(f(st), "a"); eq(f(st, "a"), "b"); eq(f(st), nil); eq(f(st), nil)
fails(function() return f() end, "table expected")
fails(function() return f({}) end, "gmatch state expected")
f, st = ("abc"):gmatch(".")
st[3] = 100; eq(f(st), nil)
st[3] = -1; fails(function() return f(st) end, "gmatch state expected")
st[3] = 1; st[1] = 5; fails(function() return f(st) end, "gmatch state expected")
st[1] = ""; st[3] = 2; eq(f(st), nil)
st[1] = "xyz"; st[3] = 2; st[4] = -1; eq(f(st), "z"); eq(f(st), nil)
fails(function() for _ in ("a"):gmatch("[a") do end end, "malformed pattern (missing ']')")
fails(function() return ("a"):gmatch(5) end, "string expected")

-- gsub: replacement string
eq(j(s:gsub("o", "0")), "hell0 w0rld|2"); eq(j(s:gsub("l+", "L")), "heLo worLd|2"); eq(j(s:gsub("x", "y")), "hello world|0")
eq(j(("abc"):gsub(".", "%0%0")), "aabbcc|3"); eq(j(s:gsub("(%w+) (%w+)", "%2 %1")), "world hello|1"); eq(j(("abc"):gsub("b", "%%")), "a%c|1")
eq(j(("abc"):gsub("b", "[%1]")), "a[b]c|1"); eq(j(("abc"):gsub("()b", "%1")), "a2c|1"); eq(j(("abc"):gsub("(a)(b)(c)", "%3%2%1%0")), "cbaabc|1")
eq(j(("abc"):gsub("^a", "x")), "xbc|1"); eq(j(("aaa"):gsub("^a", "x")), "xaa|1"); eq(j(("baa"):gsub("^a", "x")), "baa|0")
eq(j(("abc"):gsub("c$", "x")), "abx|1"); eq(j(("abc"):gsub("^", ">")), ">abc|1"); eq(j(("abc"):gsub("$", "<")), "abc<|1")
eq(j(("abc def"):gsub("%s+", "")), "abcdef|1"); eq(j(("abc"):gsub("b", 5)), "a5c|1"); eq(j(("abc"):gsub("b", "")), "ac|1")
eq(j(("a.b.c"):gsub("%.", "/")), "a/b/c|2"); eq(j(("a b"):gsub(" ", "%%20")), "a%20b|1"); eq(j(("x"):gsub("x", ("y"):rep(500))), ("y"):rep(500) .. "|1")
-- Limit on the number of replacements
eq(j(("aaa"):gsub("a", "b", 2)), "bba|2"); eq(j(("aaa"):gsub("a", "b", 0)), "aaa|0"); eq(j(("aaa"):gsub("a", "b", -1)), "aaa|0")
eq(j(("aaa"):gsub("a", "b", 100)), "bbb|3"); eq(j(("aaa"):gsub("a", "b", nil)), "bbb|3"); eq(j(("abc"):gsub("", "-", 2)), "-a-bc|2")
eq(j(("aaa"):gsub("a", "b", 1.0)), "baa|1")
-- Empty matches: an empty match right after the previous match does not count
eq(j(("hello"):gsub("", "-")), "-h-e-l-l-o-|6"); eq(j(("abc"):gsub("%w*", "x")), "x|1"); eq(j(s:gsub("o*", "x")), "xhxexlxlx xwxrxlxdx|10")
eq(j(("abc"):gsub("b*", "-")), "-a-c-|3"); eq(j((""):gsub("x", "y")), "|0"); eq(j((""):gsub("", "y")), "y|1"); eq(j((""):gsub(".*", "y")), "y|1")
eq(j(("abc"):gsub(".*", "x")), "x|1"); eq(j(("abc"):gsub(".-", "x")), "xaxbxcx|4"); eq(j(("a b"):gsub("%s*", "_")), "_a_b_|3")
eq(j(("abc"):gsub("()", "%1")), "1a2b3c4|4")
-- Errors in the replacement string
fails(function() return ("abc"):gsub("b", "%x") end, "invalid use of '%' in replacement string")
fails(function() return ("abc"):gsub("b", "x%") end, "invalid use of '%' in replacement string")
fails(function() return ("abc"):gsub("b", "%2") end, "invalid capture index %2 in replacement string")
fails(function() return ("abc"):gsub("(b)", "%1%2") end, "invalid capture index %2 in replacement string")
fails(function() return ("abc"):gsub("(b)(c)", "%9") end, "invalid capture index %9 in replacement string")
eq(j(("abc"):gsub("x", "%x")), "abc|0")         -- with no match, the replacement string is not used
fails(function() return ("a"):gsub("a", true) end, "string/function/table expected, got boolean")
fails(function() return ("a"):gsub("a") end, "bad argument #3")
fails(function() return ("a"):gsub("a", "b", "x") end, "number expected")

-- gsub: table
local vars = {name = "sal", n = 42, no = false, f = 1.5}
eq(j(("$name is $n, $no and $missing, $f"):gsub("%$(%w+)", vars)), "sal is 42, $no and $missing, 1.5|5")
eq(j(("a b"):gsub("%w", {a = "1"})), "1 b|2"); eq(j(("abc"):gsub("()", {"x", "y"})), "xaybc|4"); eq(j(("abc"):gsub("%w", {})), "abc|3")
eq(j(("k1=v1"):gsub("(%w)(%d)", {k = "K", v = "V"})), "K=V|2")       -- uses the first capture as the key
fails(function() return ("a"):gsub("a", {a = {}}) end, "invalid replacement value (a table)")
fails(function() return ("a"):gsub("a", {a = true}) end, "invalid replacement value (a boolean)")

-- gsub: function
eq(j(s:gsub("%w+", function(w) return w:upper() end)), "HELLO WORLD|2")
eq(j(("a1b2"):gsub("(%a)(%d)", function(a, d) return d .. a end)), "1a2b|2")
eq(j(("abc"):gsub("%w", function(c)
  if c == "b" then return false end
  if c == "c" then return nil end
  return 1
end)), "1bc|3")
eq(j(("abc"):gsub("%w", function() end)), "abc|3"); eq(j(("abc"):gsub("b", function() return 1.5 end)), "a1.5c|1")
eq(j(("abc"):gsub("b", function() return "" end)), "ac|1"); eq(j(("abc"):gsub("%w", string.upper)), "ABC|3"); eq(j(("abc"):gsub("%w+", string.len)), "3|1")
eq(j(("abc"):gsub("()(b)", function(p, c) return math.type(p) .. p .. c end)), "ainteger2bc|1")
eq(j(("abc"):gsub("b", function(...) return select("#", ...) .. (...) end)), "a1bc|1")
eq(j(("a b c"):gsub("%a", function(c) return c, "ignored" end, 2)), "a b c|2")
eq(j(("%41%42c"):gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end)), "ABc|2")
fails(function() return ("a"):gsub("a", function() return {} end) end, "invalid replacement value (a table)")
fails(function() return ("a"):gsub("a", function() return true end) end, "invalid replacement value (a boolean)")
fails(function() return ("a"):gsub("a", function() error("boom") end) end, "boom")
local calls = 0
eq(j(("aaaa"):gsub("a", function() calls = calls + 1 return "b" end, 3)), "bbba|3"); eq(calls, 3)
-- Allocate many objects in the callback, run collection, call gsub/gmatch again: the result buffer and the subject must not be collected
local r, c = ("x"):rep(60):gsub("x", function(ch)
  local t = {}
  for i = 1, 20 do t[i] = ch .. i end
  return table.concat(t):sub(1, 3)
end)
eq(c, 60); eq(r, ("x1x"):rep(60))
r, c = (("ab"):rep(20) .. ""):gsub("(a)(b)", function(a, b)
  collectgarbage()
  local inner = (a .. b):rep(3):gsub("b", function(x) collectgarbage() return x:upper() .. "-" end)
  local k = 0
  for _ in inner:gmatch("%u") do k = k + 1 end
  return inner .. k
end)
eq(c, 20); eq(r, ("aB-aB-aB-3"):rep(20))
do
  local subject = ("k" .. "v"):rep(30)
  local res = subject:gsub("k(v)", function(v) local junk = {} for i = 1, 10 do junk[i] = {v, i} end return ("<" .. v .. ">"):rep(8) end)
  eq(res, (("<v>"):rep(8)):rep(30))
end
do      -- the subject is referenced only by the argument slot of gsub
  local res, cnt = (("p"):rep(5) .. ("q"):rep(5)):gsub("[pq]", function(ch) collectgarbage() return ch == "p" and "q" or "p" end)
  eq(res, "qqqqqppppp"); eq(cnt, 10)
end

-- Wrong patterns: the error is reported when the matcher reaches the bad item
fails(function() return ("a"):find("[a") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[^") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[]") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[^]") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[a%") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[%]") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("[a-") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("%") end, "malformed pattern (ends with '%')")
fails(function() return ("a"):find("a%") end, "malformed pattern (ends with '%')")
fails(function() return ("a"):find("%b") end, "malformed pattern (missing arguments to '%b')")
fails(function() return ("a"):find("%bx") end, "malformed pattern (missing arguments to '%b')")
fails(function() return ("a"):find("%f") end, "malformed pattern (missing '[' after '%f')")
fails(function() return ("a"):find("%fa") end, "malformed pattern (missing '[' after '%f')")
fails(function() return ("a"):find("%f[a") end, "malformed pattern (missing ']')")
fails(function() return ("a"):find("(a") end, "malformed pattern (unfinished capture)")
fails(function() return ("a"):find("(()") end, "malformed pattern (unfinished capture)")
fails(function() return ("a"):match("a)") end, "malformed pattern (unexpected ')')")
fails(function() return ("a"):match(")") end, "malformed pattern (unexpected ')')")
fails(function() return ("a"):match("(a))") end, "malformed pattern (unexpected ')')")
fails(function() return ("a"):match("%1") end, "malformed pattern (invalid capture index %1)")
fails(function() return ("a"):match("(a%1)") end, "malformed pattern (invalid capture index %1)")
fails(function() return ("aa"):match("(a)%2") end, "malformed pattern (invalid capture index %2)")
fails(function() return ("a"):match("%0") end, "malformed pattern (invalid capture index %0)")
fails(function() return ("a"):gsub("(", "x") end, "malformed pattern (unfinished capture)")
fails(function() return ("a"):gsub("[", "x") end, "malformed pattern (missing ']')")
eq(("x"):find("a["), nil); eq(("x"):match("a%"), nil)         -- no error if the matcher does not reach the bad place (same as Lua)
fails(function() return string.match(5, "x") end, "string expected, got number")
fails(function() return ("x"):match() end, "string expected, got no value")
fails(function() return ("x"):find("x", "y") end, "number expected, got string")

-- Subject and pattern that contain 0
eq(j(("a\0b"):find("\0")), "2|2"); eq(j(("a\0b\0c"):find("b\0c")), "3|5"); eq(j(("a\0b\0c"):find("\0", 3)), "4|4"); eq(j(("a\0b"):find("\0", 1, true)), "2|2")
eq(("a\0b"):match("a.b"), "a\0b"); eq(("a\0b"):match("[\0]"), "\0"); eq(("a\0\0b"):match("a(\0+)b"), "\0\0"); eq(("a\0b"):match("%c"), "\0")
eq(j(("a\0b\0c"):gsub("\0", "-")), "a-b-c|2"); eq(j(("a\0b"):gsub("%c", "?")), "a?b|1"); eq(j(("a\0b"):gsub("b", "\0\0")), "a\0\0\0|1")
eq(("x\0y"):match("^x%c()y$"), 3); eq(("a\0\0\0b"):match("\0*", 2), "\0\0\0"); eq(#("\0x\1"):match("%b\0\1"), 3); eq(("\0a\0a"):match("^(\0a)%1$"), "\0a")
eq(j(("a\0b"):gsub("%c", {["\0"] = "Z"})), "aZb|1"); eq(collect("\0a\0b\0", "\0"), "3:\0|\0|\0"); eq(("a\0b"):match("[^\0]+$"), "b")
eq(("ab\0"):match("b\0$"), "b\0"); eq(j(("a\0"):find("%f[\0]")), "2|1"); eq(j(("\0a"):find("%f[\0]")), "3|2"); eq(j(("a\0b"):find("%f[%a]", 2)), "3|2"); eq(#("\0\0"):gsub("\0", "\0\0"), 4)
eq(j(("a\0b"):find("\0b", 1, true)), "2|3"); eq(("a\0b"):find("\0c", 1, true), nil); eq(("\0"):rep(10):match("\0-$"), ("\0"):rep(10))

-- Self-imposed limits: the number of steps and of backtrack points. Going over is an ordinary error, and later work is normal
fails(function() return ("a"):rep(40):match(("a*"):rep(40) .. "b") end, "pattern too complex")
fails(function() return ("a"):rep(40):gsub(("a*"):rep(40) .. "b", "") end, "pattern too complex")
fails(function() for _ in ("a"):rep(40):gmatch(("a-"):rep(40) .. "b") do end end, "pattern too complex")
fails(function() return ("a"):rep(40):find(("a?"):rep(40) .. ("a"):rep(40) .. "b") end, "pattern too complex")
fails(function() return ("a"):rep(300):match(("a?"):rep(300) .. "$") end, "pattern too complex")
fails(function() return ("a"):rep(10):match(("a-"):rep(300) .. "$") end, "pattern too complex")
fails(function() return ("a"):rep(200000):find(("a"):rep(1000) .. "b", 1, true) end, "pattern too complex")
eq(#("a"):rep(150):match(("a?"):rep(150)), 150); eq(#("a"):rep(150):match(("a-"):rep(150) .. "$"), 150); eq(#("a"):rep(100):match(("a*"):rep(100)), 100)
eq(("abc"):match("b"), "b"); eq(("a"):rep(500):match("a*b"), nil); eq(#("a"):rep(5000):match(".-$"), 5000); eq(#("a"):rep(5000):match(".*"), 5000)
eq(select(2, ("ab "):rep(20000):gsub("%s", "")), 20000); eq(("a"):rep(100000):find("b", 1, true), nil); eq(("a"):rep(100000):find("ab", 1, true), nil)
eq(j((("a"):rep(1000) .. "b"):find(("a"):rep(100) .. "b", 1, true)), "901|1001")

fails(function() return ("ab"):rep(3000):match("a.*c") end, "pattern too complex")     -- quadratic amount of work: a long subject goes over the limit
-- When the pattern starts with X* X+ X-, after a failure the start skips the whole run, so it is not quadratic: these forms must not hit the limit
local long = ("a"):rep(50000)
eq(long:match("a*b"), nil); eq(long:match(".*/(.*)"), nil); eq(long:match("(.-)\n"), nil); eq(long:find("%a+%d"), nil); eq(long:match("()a-b"), nil)
eq(j(long:gsub("%s+$", "")), long .. "|0"); eq(j((long .. "  "):gsub("%s+$", "")), long .. "|1"); eq(j(long:gsub("a*b", "x")), long .. "|0")
eq(collect(long, "(.-)\n"), "0:"); eq(collect(long .. "\nxy\nz", "(.-)\n"), "2:" .. long .. "|xy"); eq(#(long .. "b"):match("(a+)b"), 50000)
eq(j((("x"):rep(3000) .. "ab"):find("a+b")), "3001|3002"); eq(j(("aab ab"):gsub("a+b", "<%0>")), "<aab> <ab>|2"); eq(("aaXaaaY"):match("a+Y"), "aaaY")
eq(("aab-aab"):match("(a+)b%-%1b"), "aa"); eq(("aaab-ab"):match("(a+)b%-%1b$"), "a"); eq(("aaab-ab"):match("(a-)b%-%1b$"), "a")    -- with a back reference: cannot skip
eq(("xaaab-aab"):match("(a*)b%-%1b$"), "aa"); eq(collect("aaab-ab aab-b", "(a*)b%-%1b"), "2:a|"); eq(j(("aaab-ab"):gsub("(a+)b%-%1b", "[%1]")), "aa[a]|1")

-- A few common uses
local req = "GET /path?x=1 HTTP/1.1"
eq(j(req:match("^(%u+) (%S+) HTTP/(%d)%.(%d)$")), "GET|/path?x=1|1|1")
local fields = {}
for field in ("a,b;c d"):gmatch("[^,; ]+") do fields[#fields + 1] = field end
eq(#fields, 4); eq(fields[4], "d")
local kv = {}
for k, v in ("x = 1\ny=22\n  z  =  three  \n"):gmatch("%s*(%w+)%s*=%s*(%w+)") do kv[k] = v end
eq(kv.x, "1"); eq(kv.y, "22"); eq(kv.z, "three")
eq(("  both  "):gsub("^%s+", ""):gsub("%s+$", ""), "both"); eq(("CamelCaseName"):gsub("(%l)(%u)", "%1_%2"):lower(), "camel_case_name")
eq(("%d items"):format(3):match("^(%d+) items$"), "3"); eq(string.match("v1.22.333", "^v(%d+)%.(%d+)%.(%d+)$"), "1")
eq(string.gsub("abc", "b", "x"), "axc"); eq(string.find("abc", "(b)(c)"), 2); eq(string.gmatch("a", "a") ~= nil, true)
eq(("line1\nline2\r\nline3"):gsub("\r?\n", " "), "line1 line2 line3"); eq(("a,b"):match("^([^,]*),(.*)$"), "a")

print("patterns ok", n)
