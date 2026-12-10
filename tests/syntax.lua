-- Reports of syntax errors, line numbers, the limits of the compiler
local n = 0
local function eq(a, b)
  n = n + 1
  if a ~= b then error("check " .. n .. ": got " .. tostring(a) .. ", want " .. tostring(b), 2) end
end
local function has(msg, text)
  n = n + 1
  if not string.find(tostring(msg), text, 1, true) then error("check " .. n .. ": got '" .. tostring(msg) .. "', want '" .. text .. "'", 2) end
end
local function bad(src, text)
  local f, err = load(src)
  if f then n = n + 1; error("check " .. n .. ": compiled, want error '" .. text .. "'", 2) end
  has(err, text)
end
local function good(src)
  n = n + 1
  local f, err = load(src)
  if not f then error("check " .. n .. ": " .. tostring(err), 2) end
  return f
end

bad("x = = 1", "unexpected symbol near '='")
bad("x = 'abc", "unfinished string")
bad("x = 'abc\ndef'", "unfinished string")
bad("goto done", "goto and labels are not supported")
bad("::lbl::", "goto and labels are not supported")
bad("if x then", "'end' expected near <eof>")
bad("if x then\n\n", "'end' expected (to close 'if' at line 1) near <eof>")
bad("while true do\n x = 1\n", "'end' expected (to close 'while' at line 1)")
bad("function f()\n\n", "'end' expected (to close 'function' at line 1)")
bad("x = }", "unexpected symbol near '}'")
bad("break", "break outside a loop")
bad("function f() break end", "break outside a loop")
bad("local x <const> = 1", "attributes")
bad("--[[ never closed", "unfinished long comment")
bad("x = [[ never closed", "unfinished long string")
bad("x = [=x", "invalid long string delimiter")
bad("f(", "unexpected symbol near <eof>")
bad("1 = 2", "unexpected symbol near '1'")
bad("x = 3x", "malformed number")
bad("x = 1..2", "malformed number")
bad("x = 0x", "malformed number")
bad("function f() return ... end", "cannot use '...' outside a vararg function")
bad("x = '\\q'", "invalid escape sequence")
bad("x = '\\300'", "decimal escape too large")
bad("x = '\\xZZ'", "hexadecimal digit expected")
bad("x = '\\u{110000}'", "UTF-8 value too large")
bad("x = 1 +", "unexpected symbol near <eof>")
bad("f() = 1", "syntax error")
bad("x", "syntax error near <eof>")
bad("x.y", "syntax error")
bad("(x) = 1", "syntax error")
bad("local function", "<name> expected")
bad("local 1", "<name> expected near '1'")
bad("for i = 1 do end", "',' expected near 'do'")
bad("for i in do end", "unexpected symbol near 'do'")
bad("for 1 = 1, 2 do end", "<name> expected")
bad("for i do end", "'=' or 'in' expected")
bad("return 1 2", "'<eof>' expected near '2'")
bad("x = {1, 2", "'}' expected near <eof>")
bad("x = {\n1,\n2\n", "'}' expected (to close '{' at line 1)")
bad("x = @", "unexpected symbol near '@'")
bad("x = 1 .. ", "unexpected symbol near <eof>")
bad("and = 1", "unexpected symbol near 'and'")
bad("local a, b = 1, 2,", "unexpected symbol near <eof>")
bad("x = function() end end", "'<eof>' expected near 'end'")
bad("local t = {} t.1 = 2", "syntax error")
bad("a.b:c = 1", "function arguments expected")
bad("x = a:b", "function arguments expected")
bad("\n\nx = = 1", "(load):3:")
bad("x = 1\ny = 2\nz = ", "(load):3:")
bad("repeat x = 1", "'until' expected")
bad("if x then else else end", "'end' expected near 'else'")
bad("x = 5 5", "unexpected symbol near '5'")

-- Limits
bad("return " .. ("("):rep(300) .. "1" .. (")"):rep(300), "too many nesting levels")
bad("return " .. ("- "):rep(300) .. "1", "too many nesting levels")
bad(("do "):rep(300) .. ("end "):rep(300), "too many nesting levels")
bad("return " .. ("{"):rep(300) .. ("}"):rep(300), "too many nesting levels")
bad("return " .. ("f("):rep(300) .. (")"):rep(300), "too many nesting levels")
bad("f(" .. ("1,"):rep(260) .. "1)", "too many arguments")
local src = {}
for i = 1, 210 do src[i] = "local v" .. i .. " = " .. i end
bad(table.concat(src, "\n"), "too many local variables")
src = {}
for i = 1, 70 do src[i] = "local v" .. i .. " = " .. i end
local uses = {}
for i = 1, 70 do uses[i] = "v" .. i end
bad(table.concat(src, "\n") .. "\nreturn function() return " .. table.concat(uses, " + ") .. " end", "too many upvalues")
src = {}
for i = 1, 40 do src[i] = "a" .. i end
bad(table.concat(src, ", ") .. " = 1", "too many variables in assignment")

-- Valid but rare forms
good("return 1"); good(""); good("-- only a comment"); good("local x; local y;;; ;"); good("return"); good("do end")
good("while false do end"); good("return function(...) return ... end"); good("a = {f = function() end, [1] = 2; 3}")
good("x = a.b.c[d].e(f):g{h}'i'"); good("return;"); good("local function f() return end"); good("x = - - -1")
good("for i = 1, 2 do local function f() end end"); good("repeat local z = 1 until z"); good("return (((1)))")
eq(good("return " .. ("("):rep(40) .. "7" .. (")"):rep(40))(), 7)
eq(#good("return 'a'" .. (" .. 'a'"):rep(500))(), 501)         -- a very long concatenation does not recurse
eq(good("return 1" .. (" + 1"):rep(2000))(), 2001)
eq(good("return 1" .. (" and 1"):rep(500))(), 1)
src = {}
for i = 1, 5000 do src[i] = tostring(i) end
local bigt = good("return {" .. table.concat(src, ", ") .. "}")()
eq(#bigt, 5000); eq(bigt[5000], 5000); eq(bigt[51], 51)
src = {}
for i = 1, 300 do src[i] = "'s" .. i .. "'" end
local strs = good("return {" .. table.concat(src, ", ") .. "}")()
eq(strs[300], "s300")
src = {}
for i = 1, 180 do src[i] = "local v" .. i .. " = " .. i end
eq(good(table.concat(src, "\n") .. "\nreturn v1 + v180")(), 181)
src = {}
for i = 1, 300 do src[i] = "if x == " .. i .. " then return " .. i * 2 end
eq(good("local x = ...\n" .. table.concat(src, " else") .. " end")(250), 500)
eq(good("local a, b, c = 1, 2, 3; do local a = 10; b = a + c end; return a + b")(), 14)

-- Line numbers of runtime errors
local ok, msg = pcall(good("local x = 1\nlocal y = nil\nreturn x + y", "ln"))
has(msg, "(load):3:")
ok, msg = pcall(load("local t = {}\n\nt.a.b = 1", "ln"))
has(msg, "ln:3:")
ok, msg = pcall(load("local function f()\n error('e')\nend\nf()", "ln"))
has(msg, "ln:2: e")
ok, msg = pcall(load("local f\nf(\n1,\n2)", "ln"))
has(msg, "ln:2:")
ok, msg = pcall(load("local t = {}\nlocal s = 'a' ..\n  t", "ln"))
has(msg, "ln:2:")
ok, msg = pcall(load("\n\n\nerror('four')", "ln"))
has(msg, "ln:4: four")

-- Many different constants in one function: the compiler looks for an equal constant only in the newest ones.
-- The values must be correct when a constant comes again after many others, and the compile time must not grow
-- with the square of the number (20000 constants took seconds before, in one instruction of load).
do
  local parts = {"local a = 0.5\nlocal t = {"}
  for i = 1, 20000 do parts[#parts + 1] = (i + 0.25) .. "," end
  parts[#parts + 1] = "}\nlocal b = 0.5\nreturn t, a + b + t[1] + 1.25, 'k' .. #t"
  local t, sum, name = load(table.concat(parts))()
  eq(#t, 20000)
  eq(t[1], 1.25)
  eq(t[777], 777.25)
  eq(t[20000], 20000.25)
  eq(sum, 3.5)
  eq(name, "k20000")
end

print("syntax ok", n)
