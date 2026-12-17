#!/usr/bin/env bash
# Roda o harness CBMC paralelizado por propriedade (um cbmc --property por
# processo, xargs -P N). Uso: CBMC=/caminho/cbmc ./run_cbmc_parallel.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CBMC="${CBMC:-cbmc}"
JOBS="${JOBS:-$(nproc)}"
TIMEOUT_PER_PROP="${TIMEOUT_PER_PROP:-300}"
UNWIND="${UNWIND:-16}"
OUT="${OUT:-/tmp/opencode/cbmc_par}"
mkdir -p "$OUT"

common=("$ROOT/tests/formal/harness_ballistics.cpp" -Dfinal=
        -I "$ROOT/tests/formal/shim" -I "$ROOT/src"
        --unwind "$UNWIND" --unwinding-assertions
        --bounds-check --pointer-check --signed-overflow-check --float-overflow-check)

"$CBMC" "${common[@]}" --show-properties > "$OUT/props.txt" 2>&1
grep -oE '^Property [^:]+' "$OUT/props.txt" | awk '{print $2}' > "$OUT/ids.txt"
echo "total $(wc -l < "$OUT/ids.txt") propriedades, $JOBS workers"

export CBMC OUT TIMEOUT_PER_PROP
export COMMON_ARGS
COMMON_ARGS="$(printf '%q ' "${common[@]}")"

run_one() {
    local id="$1" rc=0
    eval "timeout \"\$TIMEOUT_PER_PROP\" \"\$CBMC\" $COMMON_ARGS --property \"\$id\"" \
        > "$OUT/$id.log" 2>&1 || rc=$?
    if [ "$rc" = 124 ]; then
        echo "$id TIMEOUT"
    elif grep -q "VERIFICATION SUCCESSFUL" "$OUT/$id.log"; then
        echo "$id SUCCESS"
    elif grep -q "VERIFICATION FAILED" "$OUT/$id.log"; then
        echo "$id FAILURE"
    else
        echo "$id OTHER_rc$rc"
    fi
}
export -f run_one

xargs -P "$JOBS" -I{} bash -c 'run_one "$@"' _ {} < "$OUT/ids.txt" > "$OUT/results.txt"
echo "DONE"
awk '{print $2}' "$OUT/results.txt" | sort | uniq -c
echo "--- nao SUCCESS ---"
grep -v ' SUCCESS$' "$OUT/results.txt" | sort || true
