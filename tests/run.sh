#!/bin/sh
# Run all tests. Called by make test in host/Makefile (the current directory is host/).
#   1. Run each functional test three times: normal; collect at every instruction (-g); with address and undefined-behavior checks, plus -g
#   2. Tests of errors and limits: check the exit code and the error message
#   3. C interface tests (the checked build)
T=../tests
fail=0

for t in basics control functions tables strings patterns gc syntax; do
    for mode in "build/sal" "build/sal -g" "build/sal-san -g"; do
        out=$($mode $T/$t.lua 2>&1)
        case "$out" in
            "$t ok"*) ;;
            *) echo "FAIL [$mode] $t: $out"; fail=1 ;;
        esac
    done
    echo "ok   $t"
done

# file | arguments | expected exit code | standard output | text that must be in standard error
expect() {
    file=$1; flags=$2; code=$3; want_out=$4; want_err=$5
    for bin in build/sal build/sal-san; do
        out=$($bin $flags $T/$file 2>/tmp/sal_err.$$)
        got=$?
        err=$(cat /tmp/sal_err.$$); rm -f /tmp/sal_err.$$
        if [ "$got" != "$code" ] || [ "$out" != "$want_out" ]; then
            echo "FAIL [$bin $flags] $file: exit $got (want $code), stdout '$out' (want '$want_out'), stderr '$err'"; fail=1
        fi
        case "$err" in
            *"$want_err"*) ;;
            *) echo "FAIL [$bin $flags] $file: stderr '$err' (want '$want_err')"; fail=1 ;;
        esac
    done
    echo "ok   $file $flags"
}
expect limit_budget.lua "-i 200000" 3 "start" "limit: instruction limit exceeded"
expect limit_budget.lua "-i 200000 -g" 3 "start" "limit: instruction limit exceeded"
expect limit_mem.lua "-m 3000000" 3 "start" "limit: not enough memory"
expect limit_mem_ok.lua "-m 400000" 0 "mem ok	1005" ""
expect err_runtime.lua "" 1 "before" "error: err_runtime.lua:3: attempt to index a nil value (key 'x')"
expect err_syntax.lua "" 1 "" "syntax error: err_syntax.lua:2: unexpected symbol near '='"
expect err_deep.lua "" 1 "" "stack overflow"
expect err_value.lua "" 1 "" "(error value is not a string)"

if build/api_test; then echo "ok   api_test"; else echo "FAIL api_test"; fail=1; fi

if [ $fail = 0 ]; then echo "ALL TESTS PASSED"; else echo "SOME TESTS FAILED"; exit 1; fi
