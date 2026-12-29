#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Build and run the host tests of the programs (tests/*_test.c). Each test
# includes the program it tests and is compiled with the host compiler,
# under AddressSanitizer + UndefinedBehaviorSanitizer, against the KoraOS
# libc itself, from the kernel checkout: its headers shadow the host's and
# its sources are built for the host with their symbols renamed
# (user/libc/tests/host_rename.h). The kernel is the libc tests' fake one
# (user/libc/tests/fake_syscall.c), which libk's syscall stubs reach through
# the kernel's user/tests/libk_host.c. So a program's printf, its file streams
# and its raw read() all end in the same fake console and in-memory
# filesystem. No cross toolchain or QEMU needed.
#
# Usage: tests/run-tests.sh   (KORAOS_KERNEL=... for the kernel checkout,
#                              default ../kernel; CC=... for the host compiler)

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
KERNEL="$(cd "${KORAOS_KERNEL:-$ROOT/../kernel}" && pwd)"
OUT="$ROOT/build/host-tests"
CC="${CC:-clang}"
LIBC="$KERNEL/user/libc"
[ -f "$KERNEL/user/tests/libk_host.c" ] || { echo "No kernel checkout at $KERNEL (set KORAOS_KERNEL)"; exit 1; }

# As the libc's own host tests (LIBC_HOST_FLAGS in user/libc/CMakeLists.txt).
LIBC_FLAGS=(
    -std=c11 -g -O1 -Wall -Wextra -Werror
    -fno-builtin -fsanitize=address,undefined -fno-sanitize-recover=all
    -fno-omit-frame-pointer
    -I "$LIBC/includes" -I "$LIBC/tests" -I "$LIBC/src/internal"
    -include "$LIBC/tests/host_rename.h"
)
USER_FLAGS=(
    "${LIBC_FLAGS[@]}"
    -I "$KERNEL/user" -I "$KERNEL/user/tests"
    -include "$KERNEL/user/tests/libk_host_rename.h"
    -DLIBK_HOST_TEST  # koraos.h: the test supplies uptime_us()
    -pthread          # host threads stand in for KoraOS threads
)

mkdir -p "$OUT/libc"
failed=0

# The whole libc and the fake kernel, once, as host objects. All but src/math:
# no program calls <math.h> yet, and that directory needs flags of its own and
# has AArch64-only files (the libc's math_test covers it).
objects=()
while IFS= read -r src; do
    name="${src#"$LIBC/"}"
    obj="$OUT/libc/${name//\//_}.o"
    "$CC" "${LIBC_FLAGS[@]}" -c -o "$obj" "$src"
    objects+=("$obj")
done < <(find "$LIBC/src" -name '*.c' -not -path '*/math/*' | sort; echo "$LIBC/tests/fake_syscall.c";
         echo "$LIBC/tests/fake_std.c")
"$CC" "${USER_FLAGS[@]}" -c -o "$OUT/libk_host.o" "$KERNEL/user/tests/libk_host.c"
objects+=("$OUT/libk_host.o")

# run_test <name> [kernel sources...]: tests/<name>_test.c, which includes the
# program it tests, plus the library sources (in the kernel's user/) it links.
run_test() {
    local name="$1"
    shift
    local sources=()
    for src in "$@"; do
        sources+=("$KERNEL/user/$src")
    done
    echo "== $name"
    if ! "$CC" "${USER_FLAGS[@]}" -o "$OUT/${name}_test" "$ROOT/tests/${name}_test.c" \
            ${sources[@]+"${sources[@]}"} "${objects[@]}"; then
        echo "   BUILD FAILED"
        failed=1
        return
    fi
    if ! "$OUT/${name}_test"; then
        failed=1
    fi
}

run_test tools
run_test demos libk/job.c libscreen/screen.c libscreen/palette.c libscreen/modes.c \
    libconsole/font.c libconsole/term.c
run_test condemo libconsole/term.c libconsole/term_render.c libconsole/font.c libscreen/screen.c libscreen/palette.c
run_test screens libscreen/screen.c libscreen/palette.c
run_test cp
run_test tone
run_test display libscreen/edid.c

if [ "$failed" -ne 0 ]; then
    echo "userland tests: FAILED"
    exit 1
fi
echo "userland tests: all passed"
