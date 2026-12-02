# source/nds — the Nintendo DS program

The DS builds the game the way the PlayStation console does (`docs/nds/plan.md`, D4 / D9): shared logic as
`SONICR_PS1` + `SONICR_PS1_CONSOLE` + `SR_NODRAW`, the host twin's files and null drawing, and the PS1 port's
portable C. Nothing draws or plays yet.

| File | Role |
|---|---|
| `Makefile` | devkitARM + libnds 2.x (calico) or the old layout, ARM9 only |
| `src/platform_nds.c` | `platform.h` + the console hooks (`sr_console.h`) on libnds: clock, pad, course arena, stop screen, `main()` |
| `src/render_stub_nds.c` | draw-side stand-ins (R_* state, front end, HUD quads), replaced by the GX backend in N1a |
| `src/sound_stub_nds.c` | silent audio and card, replaced in N4 |
| `src/srbuild.h` | the PS1 build's generated header, constant here |

`make host-check` (no devkitPro) compiles and links the same 82 files on a PC and fails on any symbol nothing provides.
Your own Sonic R data goes on the card at `fat:/sonicr`; it is never committed here.
