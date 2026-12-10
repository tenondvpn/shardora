#!/usr/bin/env bash
# Build and run the standalone Falcon-512 + LaBRADOR backend test (x86_64 AVX-512 host).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
PQ="$SRC/pq"
LAB="$PQ/third_party/labrador"
FAL="$LAB/Falcon-impl-20211101"
OUT="${OUT_DIR:-/tmp/pq_labrador_test_build}"
mkdir -p "$OUT"

CC="${CC:-gcc}"
CXX="${CXX:-g++}"

FAL_SRCS=(codec.c common.c falcon.c fft.c fpr.c keygen.c rng.c shake.c sign.c vrfy.c)
LAB_SRCS=(orthus.c orthus_pack.c pack.c labrador_core.c labradoodle.c labrador.c labrador_tail.c
          timing.c proofsystem.c constraints.c comkey.c falcon_poly.c jlproj.c gaussian.c data.c
          polx.c poly.c polz.c ntt.c aesctr.c fips202.c randombytes.c rejection.c lnp.c)

OBJS=()
for f in "${FAL_SRCS[@]}"; do
    o="$OUT/fal_${f%.c}.o"
    [ -f "$o" ] || "$CC" -O2 -w -I"$FAL" -c "$FAL/$f" -o "$o"
    OBJS+=("$o")
done

for f in "${LAB_SRCS[@]}"; do
    o="$OUT/lab_${f%.c}.o"
    [ -f "$o" ] || "$CC" -std=gnu2x -fwrapv -ffast-math -march=native -O2 -DNDEBUG -w \
        -I"$LAB" -I"$FAL" -c "$LAB/$f" -o "$o"
    OBJS+=("$o")
done

"$CC" -std=gnu2x -fwrapv -ffast-math -march=native -O2 -DNDEBUG -Wall -Wextra -Wno-unused-function \
    -I"$PQ" -I"$LAB" -I"$FAL" -c "$PQ/falcon_labrador_c.c" -o "$OUT/falcon_labrador_c.o"
OBJS+=("$OUT/falcon_labrador_c.o")

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter -I"$SRC" \
    "$HERE/falcon_labrador_test.cc" \
    "$PQ/falcon_labrador_backend.cc" \
    "$PQ/slot_table.cc" \
    "$PQ/pq_crypto.cc" \
    "${OBJS[@]}" -lm -o "$OUT/falcon_labrador_test"

"$OUT/falcon_labrador_test"
