#!/usr/bin/env bash
# Build and run the standalone src/pq tests (needs liboqs: set OQS_INC / OQS_LIB).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
OUT="${OUT_DIR:-/tmp/pq_test_build}"
mkdir -p "$OUT"
${CXX:-g++} -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
    -I"$SRC" -I"${OQS_INC:-/usr/local/include}" \
    "$HERE/pq_standalone_test.cc" "$SRC/pq/slot_table.cc" "$SRC/pq/pq_crypto.cc" "$SRC/pq/mldsa_backend.cc" \
    -L"${OQS_LIB:-/usr/local/lib}" -loqs -lcrypto -o "$OUT/pq_test"
"$OUT/pq_test"
