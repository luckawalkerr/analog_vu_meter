#!/usr/bin/env bash
# Gate da prova formal do nucleo numerico (Fase 3 do plano).
# Exit 0 = todos os claims provados. Uso: CBMC=/caminho/cbmc ./run_cbmc.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
CBMC="${CBMC:-cbmc}"

# --unwind 16 cobre o loop interno de process (<= 10 sub-passos de 5 ms)
# com folga. Este harness nao tem fill_samples/frames; 140 so piorava o
# solver. --unwinding-assertions faz o unwind virar prova: se algum loop
# precisasse de mais voltas, falharia.
# Para rodar paralelizado por propriedade: ./run_cbmc_parallel.sh
exec "$CBMC" "$ROOT/tests/formal/harness_ballistics.cpp" \
    -Dfinal= \
    -I "$ROOT/tests/formal/shim" \
    -I "$ROOT/src" \
    --unwind 16 \
    --unwinding-assertions \
    --bounds-check \
    --pointer-check \
    --signed-overflow-check \
    --float-overflow-check \
    --trace
