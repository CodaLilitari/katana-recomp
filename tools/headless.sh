#!/bin/sh
# Recompile a boot executable, build the headless runner and run it (Linux, gcc).
#   tools/headless.sh path/to/1ST_READ.BIN [extra recompile.py options]
set -e
BIN="$1"; shift
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GEN="$ROOT/generated/headless"; OBJ="$ROOT/build/headless"
rm -rf "$GEN" "$OBJ"; mkdir -p "$OBJ"
python3 -I "$ROOT/tools/recompile.py" "$BIN" --out "$GEN" "$@"
CF="-std=c11 -O1 -DKR_TRACE -D_DEFAULT_SOURCE -fno-strict-aliasing -ffp-contract=off -I$ROOT/runtime/include -I$GEN -w"
ls "$GEN"/*.c "$ROOT"/runtime/src/*.c | xargs -P"$(nproc)" -I{} sh -c 'gcc '"$CF"' -c "{}" -o "'"$OBJ"'/$(basename "{}" .c).o"'
gcc -o "$OBJ/kr_headless" "$OBJ"/*.o -lm
"$OBJ/kr_headless" "$BIN"
