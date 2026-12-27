#!/bin/sh
# Offline engine tests: plain, under ASan+UBSan and under TSan, side by side.
cd "$(dirname "$0")/.." || exit 1
mkdir -p build
run() {
    ${CXX:-g++} -std=c++17 -O1 -g -Wall -Wextra $2 src/engine.cpp tests/engine_test.cpp -o "build/engine_$1" -lpthread &&
        "build/engine_$1"
}
run plain "" > build/engine_plain.log 2>&1 & a=$!
run asan "-fsanitize=address,undefined -fno-sanitize-recover=undefined" > build/engine_asan.log 2>&1 & b=$!
run tsan "-fsanitize=thread" > build/engine_tsan.log 2>&1 & c=$!
bad=0
wait $a || bad=1; wait $b || bad=1; wait $c || bad=1
for t in plain asan tsan; do echo "== $t"; cat "build/engine_$t.log"; done
exit $bad
