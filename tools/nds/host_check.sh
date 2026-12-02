#!/bin/bash
# host_check.sh — symbol census for the Nintendo DS port. Host only: needs gcc,
# nm-compatible linker output, no devkitPro.
#
# It compiles every shared source the DS build keeps (source/sdl/src minus
# net/, gles2/ and source/nds/replaced_sources.txt) plus the DS stub files, links
# them with the host linker, and fails if any symbol is left undefined other than
# the ones platform_nds.c provides. Run it after touching shared code or the DS
# stubs: a new undefined symbol means a stub (or the platform layer) is missing.
#
# What it cannot check: libnds API names, ARM code generation, anything that
# needs the real toolchain. That is the job of `make -C source/nds`.
#
#   tools/nds/host_check.sh            (JOBS=8 CC=gcc by default)

set -uo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SDL="$ROOT/source/sdl/src"
NDS="$ROOT/source/nds"
CC="${CC:-gcc}"
JOBS="${JOBS:-8}"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/obj"

CFLAGS=(-std=gnu11 -O0 -w -DSONICR_SDL -DSONICR_NDS -DSONICR_FLOAT32
        "-DDATA_DIR=\"fat:/sonicr\"" -I"$SDL" -I"$NDS/src")

# Kept shared sources.
(cd "$SDL" && find . -name '*.c' -not -path './net/*' -not -path './gles2/*' \
    | sed 's|^\./||' | sort) > "$WORK/all.txt"
grep -vxF -f "$NDS/replaced_sources.txt" "$WORK/all.txt" > "$WORK/kept.txt" || true
EXPECT=$(wc -l < "$WORK/kept.txt")

i=0
while read -r f; do
    [ -n "$f" ] || continue
    "$CC" "${CFLAGS[@]}" -c "$SDL/$f" -o "$WORK/obj/s_$(echo "$f" | tr / _).o" 2>"$WORK/err_$i.txt" &
    i=$((i + 1))
    if (( i % JOBS == 0 )); then wait; fi
done < "$WORK/kept.txt"
wait

# DS stubs (everything in source/nds/src except the libnds platform layer).
for f in net_stub_nds render_stub_nds sound_stub_nds; do
    EXPECT=$((EXPECT + 1))
    "$CC" "${CFLAGS[@]}" -Wall -Wextra -c "$NDS/src/$f.c" -o "$WORK/obj/n_$f.o" || true
done

GOT=$(ls "$WORK"/obj/*.o 2>/dev/null | wc -l)
if [ "$GOT" -ne "$EXPECT" ]; then
    echo "FAIL: compiled $GOT of $EXPECT sources. Errors:"
    cat "$WORK"/err_*.txt | head -40
    exit 1
fi
echo "compiled $GOT sources ($((GOT - 3)) shared + 3 DS stubs)"

# Link and read what is missing / duplicated.
"$CC" -o "$WORK/check" "$WORK"/obj/*.o -lm \
    -Wl,--unresolved-symbols=report-all 2>"$WORK/link.txt" || true

if grep -qi "multiple definition" "$WORK/link.txt"; then
    echo "FAIL: duplicate definitions (a stub duplicates shared code):"
    grep -i "multiple definition" "$WORK/link.txt" | sort -u | head -20
    exit 1
fi

# Provided by platform_nds.c (not linkable on the host).
ALLOWED='^(platform_[a-z_0-9]+|s_keystate|SDL_GetTicks)$'
grep -o "undefined reference to \`[^']*'" "$WORK/link.txt" \
    | sed "s/undefined reference to \`//; s/'$//" | sort -u > "$WORK/undef.txt"
grep -Ev "$ALLOWED" "$WORK/undef.txt" > "$WORK/unexpected.txt" || true

if [ -s "$WORK/unexpected.txt" ]; then
    echo "FAIL: symbols no DS file provides:"
    sed 's/^/  /' "$WORK/unexpected.txt"
    exit 1
fi
echo "OK: only platform_nds.c symbols remain undefined ($(wc -l < "$WORK/undef.txt"))"
