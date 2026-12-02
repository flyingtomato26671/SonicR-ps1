# Sonic R → Nintendo DS: port plan

Status: **phase N0 done** (2026-12-01), N1 onward open (re-ordered the same day, section 4). Branch `nds` of this fork. Nothing in this work is sent to the
upstream repository (`jnmartin84/sonic-r`): the clone has no `upstream` remote, no pull request is opened, and pushes go
to `origin` (the fork) only.

Rules inherited from `AGENTS.md` that apply here unchanged: game data, converted packs, ROM images and pictures or
audio of game content are never committed (`.gitignore` covers `*.nds`); an effect of the original game is
simplified, not removed, without the owner's OK (plan D17); commits use the prefixes `feature:` `fix:` `chore:`
`housekeeping:` and carry no AI attribution.

## 1. Target and what is known about it

Hardware figures below are the DS's published specifications, not measurements: the first on-device (or emulator)
numbers replace them.

| | Nintendo DS (ARM9) | PlayStation port (for scale) |
|---|---|---|
| CPU | ARM946E-S, 67 MHz, **no FPU**, hardware divider and square-root unit | R3000A 33.8 MHz, no FPU, GTE |
| Main RAM | 4 MB, shared by both CPUs | 2 MiB |
| Screen | 2 × 256×192 (one shows the 3D engine) | 320×240 |
| 3D | hardware geometry + rasteriser; **2048 polygons / 6144 vertices per frame** | GPU draws what the CPU/GTE submits |
| Texture memory | up to 512 KB (VRAM banks A–D) + palette banks | 1 MiB VRAM incl. frame buffers |
| Audio | 16 channels (ARM7), PCM8/16 and IMA-ADPCM | SPU, 24 voices |
| Storage | flash card through DLDI / FAT, or NitroFS in the ROM | CD |

The DS resembles the PS1 in structure (slow CPU without FPU, hardware transform), with twice the RAM, half the
texture memory, and a hard polygon ceiling.

## 2. What the repository gives

- **Shared logic** (`source/sdl/src`, ~68,000 lines): all 67 files the DS keeps compile on the host with
  `-DSONICR_NDS`. The DC port is the model for a console backend (`source/dc`).
- **From the PS1 port**: integer replacements for every float site of the logic (`source/ps1/sr_imath.*`, plain C,
  `docs/ps1/float-sites.md`), the pool capacities and memory model (`docs/ps1/memory-model.md`), the host twin and the
  oracle that check the logic is bit-exact (`tools/ps1/`), and the face census of the five courses
  (`docs/ps1/p02-feasibility.md`).
- **Face census** (PS1 port, P02): 11,602 to 14,382 faces per course in total (track parts plus decorations); the game
  itself culls back faces (2.2–2.8 faces examined per face drawn). The PS1 build draws at about 60 % of the PC draw
  distance. Against the DS ceiling of 2048 polygons per frame this means **draw distance and decoration LOD will be
  the first budget** here too (rule D17: distance gives first, effects are simplified, not removed).
  The census sweep (`tools/ps1/census_sweep.sh`) needs the owner's game data and has not been run for the DS.

## 3. Decisions

| # | Decision | Why / status |
|---|---|---|
| D1 | **Base = shared `sdl/src` logic + a DS platform layer**, selected by `-DSONICR_NDS`, like the Dreamcast port. Not a fork of the PS1 renderer. | One logic codebase; the DC Makefile is the template. |
| D2 | **Rendering through the DS geometry engine (GX), in two steps.** The shared renderer (`render_track_d3d.c`, `render_character_d3d.c`, ...) already draws the whole world through the `R_*` API with vertices projected on the CPU (`RenderVertex`: screen x/y, `rhw`), as the Dreamcast port does. Step 1 (N1): a GX backend that takes those vertices as they are (orthographic projection, depth from `sz`; textures are affine, so some warping is expected) to get a level on screen with the least new code. Step 2 (N2): once the level runs, measure and, if the CPU projection or the warping is the problem, add a native path that submits camera-space geometry so GX projects and perspective-corrects (what the PS1 port does for the GTE). | N1 / N2. |
| D3 | **No float on the hot path.** Soft float on the ARM9 is far too slow. N0 leaves the float code as it is (correctness first); N2 enables the PS1's integer routines for the DS and re-runs the twin suite. | N2. |
| D4 | **Memory: the PC data layout does not fit; use the PS1 port's pack mode.** First real link (2026-12-02, devkitARM 16.1 + libnds 2.0.2): `DS-mode sections overflow DS ARM9 memory size (3.5 MB)`. Measured on the host objects: code ~0.6 MB, **static data 7.3 MB**, almost all in PC-sized stores: `g_vertexArrayStorage` 2,048 KiB, `g_charLightingTable` 1,258, `s_parallaxSrc32` + `s_parallaxSrcStorage` 1,248, `g_polygonStorage` 768, `g_animFrameData` 384, `g_objectStructStorage` 272, plus ~600 KiB of smaller buffers. The PS1 port already solved this (`docs/ps1/memory-model.md`): pools at measured capacities (`SR_*`, `sonicr_types.h`), the course, racers and sky read from host-converted packs (`srconv`), `SR_TRACK_FACES 0`: **1,912 KiB total on a 2 MiB console**. Decision (implemented in N0b): the DS shares that logic path (D9) instead of keeping the PC format with cut-down pools (which would still need ~2.4 MB of static data and leave no room for GX textures). Needs: the pack reader / course loaders of `source/ps1` made portable (they are plain C behind `SONICR_PS1` / `SR_NODRAW`), a DS target for `srconv`, and the DS render backend drawing from packs (the PS1's is GPU-specific). | N0b / N1. |
| D5 | **Data**: your own Sonic R files on the flash card at `fat:/sonicr` (`DATA_DIR`). No runtime asset decoding: a host converter prepares what the DS reads (a `nds` target for `srconv`, the PS1's is GPU-specific). | N4. |
| D6 | **Audio**: libnds/maxmod; effects as ADPCM or 8-bit PCM, music streamed from the card. Silent until then. | N3. |
| D7 | **Network cut** (no BearSSL / UPnP / matchmaker on the DS). `net_stub_nds.c` reports "no network", offline semantics as in `net/network.c`. Two-player split screen: undecided (the PS1 port cut it for cost, D58). | N0 done / N6. |
| D8 | **Verification**: host twin + oracle for logic exactness, an emulator (melonDS / DeSmuME) for runs, real hardware last. | The authoring environment has no ARM toolchain and no game data, so nothing here has run. |
| D9 | **One unified codebase, PS1 and DC as references, not forks.** Dreamcast is the reference for the `R_*` backend and the console seams in shared code (43 files with `SONICR_DC` sites); PS1 is the reference for integer maths, pool sizes and the memory model, the face census, and the twin/oracle checks. Every DS change to shared code goes behind `SONICR_NDS` (or an existing console macro) and must leave the PC, DC and PS1 builds unchanged (`make -C source/ps1 twin` stays green). | rule. |
| D10 | **Vertical slice first**: one course (Resort Island) that starts by itself, with physics, Sonic and his animations; no menus, HUD or audio at first. Optimise there, then course by course. The boot path is a debug entry behind `SONICR_NDS` that sets the same state the menus would; the game's own attract demo (`island.dem`, recorded Resort Island race) is the fallback for a first moving scene. | N1. |

## 4. Phases

| Phase | Content | Status |
|---|---|---|
| **N0** | Skeleton (compiles and links against the real devkitARM / libnds 2.0.2 except for the RAM overflow above): `source/nds/` Makefile, platform layer (input, timers, FAT, video mode), inert net / render / sound layers so the program links and boots to a blank screen; host symbol check | **done, host-verified only** |
| N0b | Make the link fit: the DS builds the game as the PS1 console does (`SONICR_PS1` + `SONICR_PS1_CONSOLE` + `SR_NODRAW`, the host twin's files and nulls, PS1's `sr_imath.c` / `pack_core.c` / `game/sr_course.c`, DS platform and stand-ins). Host link of the 82-file set: **961 KiB static** (was 7.3 MiB). Next: the real ARM link, then a first `.nds` that boots | **host-verified; ARM build pending** |
| N1a | GX backend (D2 step 1): state, texture upload from the 16-bit tpage buffers, triangles and quads; the track of Resort Island on screen | open |
| N1b | Debug boot straight into a Resort Island race (D10): the game's loaders read the data from `fat:/sonicr`, the physics step runs, a fixed camera follows the player | open |
| N1c | Sonic and his animations (model load, animation tables, character draw), for playtesting | open |
| N2 | Optimise the slice: polygon budget (2048/frame), draw distance and decoration LOD, integer logic from the PS1 port (D3), 30 fps, twin suite exact | open |
| N3 | The other courses, one by one, each profiled and tuned as needed | open |
| N4 | Audio driver (D6) | open |
| N5 | Menus, HUD, save games on the card, touch screen (bottom screen: map/HUD) | open |
| N6 | Polish, remaining characters and modes, hardware checklist | open |

## 5. Symbol census (how N0's stubs were chosen)

The renderer, sound, SDL platform and network files cannot be used on the DS, so every symbol the remaining shared code
needs from them had to exist. The list was **computed, not guessed**: the 67 kept shared sources were compiled on the
host with `-DSONICR_NDS`, and the undefined symbols read from the objects (about 120). They fall into: the `R_*` render
API and frame hooks (`render_stub_nds.c`), sound effects and CD audio (`sound_stub_nds.c`), the network and matchmaker
layers (`net_stub_nds.c`), and the platform layer (`platform_nds.c`).

`tools/nds/host_check.sh` (also `make -C source/nds host-check`) repeats this: it compiles the kept sources and the
stubs, links them with the host linker, and fails on any undefined symbol that `platform_nds.c` does not provide and on
duplicate definitions. Run it after changing shared code. The list of files the DS replaces is a single file,
`source/nds/replaced_sources.txt`, read by both the Makefile and the script.

## 6. What N0 has and has not been checked

Checked (on the host, 2026-12-01):

- 67 shared sources + 3 stub files compile; the stubs are clean under `-Wall -Wextra`.
- Link: only the 11 symbols of `platform_nds.c` remain undefined; no duplicate definitions.
- `platform_nds.c` passes a syntax and type check against a hand-written shim of the libnds names it uses.
- The Makefile, run with a stand-in `ds_rules`, selects 67 shared + 4 DS sources, none of the excluded ones, with the
  expected link line.

**Not checked**: any compile with the real devkitARM, the libnds API names (`TIMER_*`, `scanKeys`, `fatInitDefault`,
`glInit`, …), the `.nds` packaging rule of the installed `ds_rules`, ARM code size, and running anything. Expect small
fixes on the first real build.

## 7. Build (step by step: [build.md](build.md))

```bash
export DEVKITPRO=/opt/devkitpro
export DEVKITARM=$DEVKITPRO/devkitARM
make -C source/nds            # -> source/nds/build/sonicr.nds
make -C source/nds host-check # no devkitPro needed
```

Put your own Sonic R data folder at `fat:/sonicr` on the card (or the emulator's virtual SD). N0 draws nothing and
plays nothing; a blank top screen with no crash is the expected result. Send back the compiler or linker output if the
first build fails.

## 8. Risks

- **Polygon ceiling (2048 / 6144 vertices)**: the largest unknown; needs the face census on the DS's own culling.
- **CPU**: without the integer work of N2 the logic will not hold 30 fps.
- **Texture VRAM** at half the PS1's: some courses used up to 10 texture pages (`p02-feasibility.md`).
- **Toolchain drift**: libnds changed its internals recently (calico); N0 uses only long-stable names, but this is
  unverified.
