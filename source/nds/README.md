# source/nds — the Nintendo DS program

Phase N0 of the DS port (`docs/nds/plan.md`): the program builds from the shared game logic in `../sdl/src` plus the
files here, and is meant to boot to a blank screen. It draws nothing and plays nothing yet.

| File | Role |
|---|---|
| `Makefile` | devkitARM + libnds, ARM9 only (`export DEVKITARM=...`, `make`) |
| `replaced_sources.txt` | shared files the DS replaces (read by the Makefile and by `tools/nds/host_check.sh`) |
| `src/platform_nds.c` | `platform.h` on libnds: video mode, buttons, timers, FAT |
| `src/render_stub_nds.c` | blank `R_*` renderer, replaced by the GX backend in N1 |
| `src/sound_stub_nds.c` | silent audio, replaced in N3 |
| `src/net_stub_nds.c` | "no network": the DS port has no online play |

Not built against a real devkitARM yet. `make host-check` (no devkitPro needed) verifies the symbol set.
Your own Sonic R data goes on the card at `fat:/sonicr`; it is never committed here.
