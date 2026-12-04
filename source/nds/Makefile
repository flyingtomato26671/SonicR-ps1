# Sonic R Nintendo DS build (devkitARM + libnds), ARM9 only.
#
#   export DEVKITPRO=/opt/devkitpro
#   export DEVKITARM=$DEVKITPRO/devkitARM
#   make -C source/nds            # -> source/nds/build/sonicr.nds
#
# The DS builds the game the way the PlayStation console does (plan D4 / D9):
# SONICR_PS1 + SONICR_PS1_CONSOLE + SR_NODRAW, from
#   - the host twin's file set and its null stand-ins (../sdl: twin-files / twin-nulls),
#   - the oracle's silent mixer (oracle/sdl_fake.c) and src/hud_full.c,
#   - the PlayStation port's portable C (../ps1: sr_imath.c, pack_core.c, game/sr_course.c),
#   - the DS's own files (src/: platform, draw and sound stand-ins).
# tools/nds/host_check.sh compiles and links the same set on a PC.
#
# Game data is NOT part of the ROM: copy your own Sonic R data folder to
# fat:/sonicr on the flash card (or the emulator's virtual SD card).
#
# Status: phase N0b (docs/nds/plan.md). Compiles against devkitARM + libnds 2.0.2;
# the link of the PC data layout overflowed the ARM9's 3.5 MB (this set does not).

ifeq ($(strip $(DEVKITARM)),)
$(error "Set DEVKITARM first: export DEVKITARM=<path to>/devkitARM")
endif

export DEVKITPRO ?= $(abspath $(DEVKITARM)/..)
LIBNDS     ?= $(DEVKITPRO)/libnds

# Two build layouts. The first is the one the official examples use (nds-examples, verified on the owner's install:
# hello_world runs): devkitARM's ds_rules, which brings the .nds rule (ndstool, ARM7 binary, icon) and the calico
# defines/includes, and the specs ds_arm9.specs (ds_arm9.ld / ds_arm9_crt0 of devkitARM). Our first attempt linked
# calico's own ds9.specs directly and the program crashed in ITCM (calico's loader did not populate it); that layout
# is kept as NDS_LAYOUT=calico for reference only.
NDS_LAYOUT ?= rules
ifeq ($(NDS_LAYOUT),calico)
  include $(DEVKITARM)/base_rules
  NDS_SPECS := -specs=$(DEVKITPRO)/calico/share/ds9.specs
  NDS_INC   := -I$(DEVKITPRO)/calico/include
  NDS_LIBP  := -L$(DEVKITPRO)/calico/lib
  NDS_DEFS  := -D__NDS__
  NDS_LIBS  := -lcalico_ds9
  NDS_OWN_NDS_RULE := 1
else
  include $(DEVKITARM)/ds_rules
  NDS_SPECS := -specs=ds_arm9.specs
  NDS_INC   :=
  NDS_LIBP  := -L$(DEVKITPRO)/calico/lib
  NDS_DEFS  := $(_EXTRADEFS)
  NDS_LIBS  := -lcalico_ds9
endif

NDS_SRCDIR := src
BUILDDIR   := build
TARGET     := sonicr
OUTPUT     := $(BUILDDIR)/$(TARGET)

GAME_TITLE     := Sonic R
GAME_SUBTITLE1 := Nintendo DS port
GAME_SUBTITLE2 := fan port, not for sale

# Source lists. SDL_C: paths relative to ../sdl (src/..., twin/..., oracle/...), as the twin's Makefile names them.
SDL_C := $(shell $(MAKE) -s -C ../sdl PS1SIM=1 NODRAW=1 twin-files) \
         $(filter-out %null_oracle.c,$(shell $(MAKE) -s -C ../sdl PS1SIM=1 NODRAW=1 twin-nulls)) \
         oracle/sdl_fake.c src/hud_full.c
PS1_C := sr_imath.c pack_core.c game/sr_course.c
NDS_C := $(shell find $(NDS_SRCDIR) -name '*.c')

# Objects mirror the source paths under build/{sdl,ps1,nds}/.
SDL_OBJS := $(patsubst %.c,$(BUILDDIR)/sdl/%.o,$(SDL_C))
PS1_OBJS := $(patsubst %.c,$(BUILDDIR)/ps1/%.o,$(PS1_C))
NDS_OBJS := $(patsubst %.c,$(BUILDDIR)/nds/%.o,$(NDS_C))
OBJS     := $(SDL_OBJS) $(PS1_OBJS) $(NDS_OBJS)

ARCH   := -march=armv5te -mtune=arm946e-s

# SONICR_PS1: the shared logic without floating point (sr_imath), pools at the PlayStation's measured capacities.
# The specs file is given when compiling too, not only when linking: nds.h checks the platform macros the specs define.
CFLAGS := -std=gnu11 -O2 -g $(ARCH) -mthumb -mthumb-interwork \
          $(NDS_SPECS) $(NDS_INC) $(NDS_DEFS) \
          -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-common \
          -Wall -Wno-unused -Wno-parentheses -Wno-strict-aliasing \
          -Wno-unused-result -Wno-misleading-indentation -Wno-array-bounds \
          -Wno-maybe-uninitialized -Wno-type-limits -Wno-stringop-overflow \
          -Wno-unused-but-set-variable -Wno-implicit-fallthrough -Wno-pointer-sign \
          -DARM9 -DSONICR_SDL -DSONICR_PS1 -DSONICR_PS1_CONSOLE -DSR_NODRAW -DSONICR_NDS \
          -DDATA_DIR='"fat:/sonicr"' \
          -I$(NDS_SRCDIR) -I../sdl/src -I../sdl/src/sound -I../sdl/src/input \
          -I../sdl/oracle/shim -I../sdl/oracle -I../sdl/twin -I../ps1 -I../ps1/game \
          -I$(DEVKITPRO)/libnds/include $(EXTRA_CFLAGS)

LDFLAGS := $(NDS_SPECS) -g $(ARCH) -mthumb -mthumb-interwork \
           -Wl,--gc-sections -Wl,-Map,$(OUTPUT).map
# Explicit paths: ds_rules redefines LIBNDS, and the link lost -L<libnds>/lib (cannot find -lfat / -lnds9).
LIBPATHS := -L$(DEVKITPRO)/libnds/lib -L$(DEVKITPRO)/calico/lib
# calico (libnds 2.x base: threads, block devices, keypad, ...) is a dependency of
# libnds9 and libfat; the group makes the order of the three irrelevant.
LIBS     := -Wl,--start-group -lfat -lnds9 $(NDS_LIBS) -Wl,--end-group -lm

.PHONY: all clean host-check

all: $(OUTPUT).nds

# Packaging: the rules layout uses ds_rules' "%.nds: %.elf" (GAME_TITLE / GAME_SUBTITLE*, default icon, ARM7 binary).
$(OUTPUT).nds: $(OUTPUT).elf
ifeq ($(NDS_LAYOUT),calico)
	ndstool -c $@ -9 $< -7 $(DEVKITPRO)/calico/bin/ds7_maine.elf
endif

$(OUTPUT).elf: $(OBJS) | $(BUILDDIR)
	$(CC) $(LDFLAGS) $(OBJS) $(LIBPATHS) $(LIBS) -o $@

$(BUILDDIR):
	mkdir -p $(BUILDDIR)

$(BUILDDIR)/sdl/%.o: ../sdl/%.c | $(BUILDDIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILDDIR)/ps1/%.o: ../ps1/%.c | $(BUILDDIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILDDIR)/nds/%.o: %.c | $(BUILDDIR)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

clean:
	rm -rf $(BUILDDIR)

# Host-only symbol check, no devkitPro needed (see tools/nds/host_check.sh).
host-check:
	../../tools/nds/host_check.sh
