#!/bin/sh
# Run all tests. Called by make test in host/Makefile (the current directory is host/).
#   1. Run each functional test three times: normal; collect at every instruction (-g); with address and undefined-behavior checks, plus -g
#   2. Tests of errors and limits: check the exit code and the error message
#   3. C interface tests (the checked build)
T=../tests
fail=0

ERR=$(mktemp) || exit 1
trap 'rm -f "$ERR"' EXIT INT TERM

# A functional test passes only if the exit code is 0 and the output is one line, "<name> ok" and the number of checks: a report from the checked build is a failure.
for t in basics control functions tables strings patterns gc syntax; do
    good=1
    for mode in "build/sal" "build/sal -g" "build/sal-san -g"; do
        out=$($mode $T/$t.lua 2>&1)
        got=$?
        lines=$(printf '%s\n' "$out" | wc -l)
        case "$out" in
            "$t ok	"[0-9]*) ;;
            *) lines=0 ;;
        esac
        if [ "$got" != 0 ] || [ "$lines" != 1 ]; then
            echo "FAIL [$mode] $t: exit $got: $out"; fail=1; good=0
        fi
    done
    if [ $good = 1 ]; then echo "ok   $t"; fi
done

# file | arguments | expected exit code | standard output | text that must be in standard error
expect() {
    file=$1; flags=$2; code=$3; want_out=$4; want_err=$5
    good=1
    for bin in build/sal build/sal-san; do
        out=$($bin $flags $T/$file 2>"$ERR")
        got=$?
        err=$(cat "$ERR")
        if [ "$got" != "$code" ] || [ "$out" != "$want_out" ]; then
            echo "FAIL [$bin $flags] $file: exit $got (want $code), stdout '$out' (want '$want_out'), stderr '$err'"; fail=1; good=0
        fi
        if [ -z "$want_err" ]; then
            # no error text is expected: standard error must be empty
            if [ -n "$err" ]; then echo "FAIL [$bin $flags] $file: stderr '$err' (want nothing)"; fail=1; good=0; fi
        else
            case "$err" in
                *"$want_err"*) ;;
                *) echo "FAIL [$bin $flags] $file: stderr '$err' (want '$want_err')"; fail=1; good=0 ;;
            esac
        fi
    done
    if [ $good = 1 ]; then echo "ok   $file $flags"; fi
}
expect limit_budget.lua "-i 200000" 3 "start" "limit: instruction limit exceeded"
expect limit_budget.lua "-i 200000 -g" 3 "start" "limit: instruction limit exceeded"
expect limit_mem.lua "-m 3000000" 3 "start" "limit: not enough memory"
expect limit_mem_ok.lua "-m 400000" 0 "mem ok	1005" ""
expect err_runtime.lua "" 1 "before" "error: err_runtime.lua:3: attempt to index a nil value (key 'x')"
expect err_syntax.lua "" 1 "" "syntax error: err_syntax.lua:2: unexpected symbol near '='"
expect err_deep.lua "" 1 "" "stack overflow"
expect err_value.lua "" 1 "" "(error value is not a string)"

# The script comes through a pipe, which has no size: small, and larger than the first buffer of the reader.
good=1
for bin in build/sal build/sal-san; do
    out=$(printf 'print(1 + 1)\n' | $bin /dev/stdin 2>&1)
    if [ "$?" != 0 ] || [ "$out" != 2 ]; then echo "FAIL [$bin] pipe: $out"; fail=1; good=0; fi
    out=$( (awk 'BEGIN { for (i = 0; i < 4000; i++) print "x = (x or 0) + 1" }'; echo 'print(x)') | $bin /dev/stdin 2>&1)
    if [ "$?" != 0 ] || [ "$out" != 4000 ]; then echo "FAIL [$bin] long pipe: $out"; fail=1; good=0; fi
done
if [ $good = 1 ]; then echo "ok   script from a pipe"; fi

if build/api_test; then echo "ok   api_test"; else echo "FAIL api_test"; fail=1; fi

if [ $fail = 0 ]; then echo "ALL TESTS PASSED"; else echo "SOME TESTS FAILED"; exit 1; fi
