#!/bin/sh
# Reproducible Stage 0 -> Stage 1 bootstrap check for v0.0.6.
# Usage: scripts/bootstrap.sh [build-dir]
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD=${1:-"$ROOT/build"}
case "$BUILD" in
  /*) ;;
  *) BUILD="$ROOT/$BUILD" ;;
esac
ZAG="$BUILD/zag"

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" -j"${JOBS:-4}"

echo "== toolchain =="
"${CC:-cc}" --version | head -1
cmake --version | head -1
"$ZAG" version
git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || true

echo "== build Stage 1 lexer with Stage 0 =="
(cd "$BUILD" && "$ZAG" build "$ROOT/compiler/selfhost/lexer_driver.zag" -o "$BUILD/selfhost-zlexer")

echo "== build Stage 1 parser with Stage 0 =="
(cd "$BUILD" && "$ZAG" build "$ROOT/compiler/selfhost/parser_driver.zag" -o "$BUILD/selfhost-zparser")

echo "== differential tests (Stage 0 reference vs Stage 1) =="
python3 "$ROOT/tests/differential/lexer_diff.py" \
    --zag "$ZAG" \
    --ref "$BUILD/lexer_ref" \
    --src "$ROOT"
python3 "$ROOT/tests/differential/parser_diff.py" \
    --zag "$ZAG" \
    --ref "$BUILD/ast_ref" \
    --src "$ROOT"

echo "== bootstrap smoke tests =="
ctest --test-dir "$BUILD" \
    -R 'test_file_hash|test_lexer|zag_integration|zag_incremental|zag_selfhost_lexer|zag_selfhost_parser' \
    --output-on-failure

echo "bootstrap check passed (Stage 0 is still the compiler; Stage 2 absent)"
