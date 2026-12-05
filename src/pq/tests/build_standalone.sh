#!/usr/bin/env bash
# Build and run the standalone src/pq tests against the Falcon sources bundled with LaZer.
# Usage: FALCON_DIR=/path/to/lazer/third_party/Falcon-impl-20211101 bash build_standalone.sh
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
OUT="${OUT_DIR:-/tmp/pq_test_build}"
CXX="${CXX:-g++}"
CC="${CC:-gcc}"
mkdir -p "$OUT"

DEFS=""
OBJS=""
if [[ -n "${FALCON_DIR:-}" ]]; then
    DEFS="-DSHARDORA_PQ_FALCON"
    for f in codec common falcon fft fpr keygen rng shake sign vrfy; do
        $CC -O2 -DFALCON_FPNATIVE -I"$FALCON_DIR" -c "$FALCON_DIR/$f.c" -o "$OUT/falcon_$f.o"
        OBJS="$OBJS $OUT/falcon_$f.o"
    done
fi

$CXX -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter $DEFS \
    -I"$SRC" -I"${FALCON_DIR:-.}" \
    "$HERE/pq_standalone_test.cc" "$SRC/pq/slot_table.cc" "$SRC/pq/pq_crypto.cc" "$SRC/pq/falcon_pack_backend.cc" \
    $OBJS -o "$OUT/pq_test"
"$OUT/pq_test"
