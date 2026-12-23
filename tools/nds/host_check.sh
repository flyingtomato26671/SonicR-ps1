#!/bin/bash
# host_check.sh — symbol check of the Nintendo DS build, host only (gcc and make; no devkitPro).
#
# The DS compiles the shared game as the PlayStation console does (SONICR_PS1 + SONICR_PS1_CONSOLE + SR_NODRAW): the
# host twin's file set and null stand-ins (`make -C source/sdl PS1SIM=1 NODRAW=1 twin-files / twin-nulls`), the
# oracle's silent mixer (oracle/sdl_fake.c), hud_full.c, the PS1 port's portable C (sr_imath.c, pack_core.c,
# game/sr_course.c) and the DS files in source/nds/src. This script compiles exactly that, links it with the host
# linker, and fails if a symbol other than the libnds functions of tools/nds/shim is left undefined, or defined twice.
# It also prints the static memory of the set (data + bss), the number the first real link hit (plan D4).
# It cannot check libnds names, ARM code or running anything: `make -C source/nds` does the first two.
#
#   tools/nds/host_check.sh        (JOBS=8 CC=gcc)
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SDL="$ROOT/source/sdl"; PS1="$ROOT/source/ps1"; NDS="$ROOT/source/nds"; SHIM="$ROOT/tools/nds/shim"
CC="${CC:-gcc}"; JOBS="${JOBS:-8}"
WORK="$(mktemp -d)"; trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/obj"

# source list: "<root-dir>|<path relative to it>"
{
  for f in $(make -s -C "$SDL" PS1SIM=1 NODRAW=1 twin-files) \
           $(make -s -C "$SDL" PS1SIM=1 NODRAW=1 twin-nulls | tr ' ' '\n' | grep -v null_oracle) \
           oracle/sdl_fake.c src/hud_full.c; do echo "$SDL|$f"; done
  for f in sr_imath.c pack_core.c game/sr_course.c game/racers.c game/objects.c game/hud.c game/front.c; do echo "$PS1|$f"; done
  for f in $(cd "$NDS" && find src -name '*.c' | sort); do echo "$NDS|$f"; done
} | sort -u > "$WORK/list.txt"

INC=(-I"$NDS/src" -I"$SDL/src" -I"$SDL/src/sound" -I"$SDL/src/input" -I"$SDL/oracle/shim" -I"$SDL/oracle"
     -I"$SDL/twin" -I"$PS1" -I"$PS1/game")
DEF=(-DSONICR_SDL -DSONICR_PS1 -DSONICR_PS1_CONSOLE -DSR_NODRAW -DSONICR_NDS "-DDATA_DIR=\".\"")
# The PS1 headers assert struct sizes for a 32-bit target (front.h: sizeof(SrFrontModel) == 88). This host is 64-bit, so
# the asserts are compiled out here; the ARM build (make -C source/nds) is where they are checked, pointers being 32 bits.
DEF+=("-D_Static_assert(a,b)=")

i=0; N=$(wc -l < "$WORK/list.txt")
while IFS='|' read -r base f; do
    o="$WORK/obj/$(echo "$base/$f" | md5sum | cut -c1-12).o"
    extra=(); [ "$base" = "$NDS" ] && extra=(-I"$SHIM"); [ "$f" = "src/net_nds.c" ] && extra+=(-D__BLOCKSDS__) # the DSWiFi code is compiled against tools/nds/shim/dswifi9.h
    "$CC" -std=gnu11 -O1 -w "${INC[@]}" "${extra[@]}" "${DEF[@]}" -c "$base/$f" -o "$o" 2>"$o.err" || echo "$f" >> "$WORK/fail.txt" &
    i=$((i + 1)); (( i % JOBS == 0 )) && wait
done < "$WORK/list.txt"
wait
if [ -s "$WORK/fail.txt" ]; then
    echo "FAIL: did not compile: $(tr '\n' ' ' < "$WORK/fail.txt")"
    cat "$WORK"/obj/*.err | grep -E "error" | head -20
    exit 1
fi
echo "compiled $N sources"

"$CC" -o "$WORK/check" "$WORK"/obj/*.o -lm -Wl,--unresolved-symbols=report-all 2>"$WORK/link.txt" || true
if grep -qi "multiple definition" "$WORK/link.txt"; then
    echo "FAIL: defined twice:"; grep -i "multiple definition" "$WORK/link.txt" | sort -u | head -20; exit 1
fi
ALLOWED='^(defaultExceptionHandler|irqEnable|irqSet|lcdMainOnTop|videoSetMode|videoSetModeSub|swiWaitForVBlank|scanKeys|keysHeld|keysDown|touchRead|mmInit|mmStreamOpen|mmStreamClose|enterCriticalSection|leaveCriticalSection|consoleDemoInit|consoleInit|iprintf|fatInitDefault|nds_shim_reg|nds_shim_gfx|nds_shim_vram|vramSetBank[A-I]|videoBgEnableSub|nds_shim_bg|nds_shim_pal|nds_shim_sub|nds_shim_dispcnt|nds_shim_oam|nds_shim_spal|nds_shim_sgfx|glInit|glEnable|glAlphaFunc|glClearColor|glClearPolyID|glClearDepth|glViewport|glFlush|glCallList|DC_FlushRange|soundPlaySample|soundKill|soundEnable|Wifi_[A-Za-z]+|soundSetVolume|soundSetFreq)$'
grep -o "undefined reference to \`[^']*'" "$WORK/link.txt" | sed "s/undefined reference to \`//; s/'$//" | sort -u > "$WORK/undef.txt"
grep -Ev "$ALLOWED" "$WORK/undef.txt" > "$WORK/bad.txt" || true
if [ -s "$WORK/bad.txt" ]; then echo "FAIL: nothing provides:"; sed 's/^/  /' "$WORK/bad.txt"; exit 1; fi
echo "OK: only libnds functions remain undefined ($(wc -l < "$WORK/undef.txt"))"
size -t "$WORK"/obj/*.o | tail -1 | awk '{printf "static memory of the set: code %d, data %d, bss %d bytes (data+bss %.0f KiB; was 7.3 MiB with the PC layout)\n", $1,$2,$3,($2+$3)/1024}'
