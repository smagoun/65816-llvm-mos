#!/usr/bin/env bash
# Build the entire W65816 runtime — assemble *.s, compile *.c.
# Run after editing anything under runtime/src/.

set -euo pipefail
PROJECT_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LLVM_MC="$PROJECT_ROOT/tools/llvm-mos-build/bin/llvm-mc"
CLANG="$PROJECT_ROOT/tools/llvm-mos-build/bin/clang"
# Apply CPU/memory caps so a runaway backend bug can't OOM-kill the
# entire tmux scope.  Use `|| true` so when invoked from a parent that
# has already lowered the limit (e.g. smokeTest.sh sets 90s), we keep
# the parent's tighter cap rather than failing the build.
ulimit -v $((10 * 1024 * 1024)) 2>/dev/null || true
ulimit -t 1200 2>/dev/null || true

[ -x "$LLVM_MC" ] || { echo "llvm-mc not found at $LLVM_MC" >&2; exit 1; }
[ -x "$CLANG" ]   || { echo "clang not found at $CLANG" >&2; exit 1; }

SRC="$PROJECT_ROOT/runtime/src"
OUT="$PROJECT_ROOT/runtime"

asm() {
    local s="$1"
    local o="$OUT/$(basename "${s%.s}").o"
    echo "  AS  $(basename "$s")"
    "$LLVM_MC" -arch=w65816 -filetype=obj "$s" -o "$o"
}

cc() {
    local c="$1"
    local o="$OUT/$(basename "${c%.c}").o"
    local extra=("${@:2}")
    echo "  CC  $(basename "$c")"
    "$CLANG" -target w65816 -O2 -ffunction-sections \
        "${extra[@]}" \
        -I"$PROJECT_ROOT/runtime/include" \
        -c "$c" -o "$o"
}

asm "$SRC/crt0.s"
asm "$SRC/crt0Gsos.s"
asm "$SRC/crt0Gno.s"
asm "$SRC/gnoKernel.s"
asm "$SRC/gnoGsos.s"
cc  "$SRC/libcGno.c"
asm "$SRC/libgcc.s"
cc  "$SRC/libc.c"
cc  "$SRC/strtol.c"
cc  "$SRC/snprintf.c"
cc  "$SRC/sscanf.c"
cc  "$SRC/qsort.c"
cc  "$SRC/extras.c"
cc  "$SRC/strtok.c"
cc  "$SRC/timeExt.c"
cc  "$SRC/math.c"
cc  "$SRC/softFloat.c"
cc  "$SRC/libcxxabi.c"
cc  "$SRC/libcxxabiSjlj.c"
cc  "$SRC/desktop.c"
cc  "$SRC/sound.c"
cc  "$SRC/eventLoop.c"
asm "$SRC/iigsGsos.s"
asm "$SRC/iigsToolbox.s"
# softDouble.c builds at -O2.  dpack is noinline to dodge a backend
# stack-slot aliasing bug; dclass stays inline because pointer-arg
# stores from a noinline boundary use DBR-relative addressing (broken
# under DBR != 0).  Both choices documented in the source.
cc  "$SRC/softDouble.c"

echo "runtime built: $(ls -1 "$OUT"/*.o | wc -l) objects"
