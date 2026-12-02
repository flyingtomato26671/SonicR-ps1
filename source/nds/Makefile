# Sonic R Nintendo DS build (devkitARM + libnds), ARM9 only.
#
#   export DEVKITPRO=/opt/devkitpro
#   export DEVKITARM=$DEVKITPRO/devkitARM
#   make -C source/nds            # -> source/nds/build/sonicr.nds
#
# The game logic is shared with the SDL build (../sdl/src). Files the DS
# replaces are listed in replaced_sources.txt (one path per line, relative to
# ../sdl/src); the network stack (net/) and the GLES2 backend (gles2/) are
# left out entirely. The DS versions live in src/.
#
# Game data is NOT part of the ROM: copy your own Sonic R data folder to
# fat:/sonicr on the flash card (or the emulator's virtual SD card).
#
# Status: phase N0 (docs/nds/plan.md). Never built against a real devkitARM
# yet: the first build may need small fixes.

ifeq ($(strip $(DEVKITARM)),)
$(error "Set DEVKITARM first: export DEVKITARM=<path to>/devkitARM")
endif

export DEVKITPRO ?= $(abspath $(DEVKITARM)/..)
LIBNDS     ?= $(DEVKITPRO)/libnds

# Two libnds layouts exist. libnds 2.x (calico) keeps its specs (ds9.specs) and
# make rules (ds.mk) under $(DEVKITPRO)/calico/share, with no ds_rules; the old
# libnds has ds_rules in devkitARM. Detected by the calico specs file.
ifneq ($(wildcard $(DEVKITPRO)/calico/share/ds9.specs),)
  include $(DEVKITARM)/base_rules
  NDS_SPECS := -specs=$(DEVKITPRO)/calico/share/ds9.specs
  NDS_INC   := -I$(DEVKITPRO)/calico/include
  NDS_LIBP  := -L$(DEVKITPRO)/calico/lib
  NDS_DEFS  := -D__NDS__
  NDS_LIBS  := -lcalico_ds9
  ifneq ($(wildcard $(DEVKITPRO)/calico/share/ds.mk),)
    include $(DEVKITPRO)/calico/share/ds.mk
  endif
else
  include $(DEVKITARM)/ds_rules
  NDS_SPECS := -specs=ds_arm9.specs
  NDS_INC   :=
  NDS_LIBP  :=
  NDS_DEFS  :=
  NDS_LIBS  :=
endif

NDS_SRCDIR := src
SDL_SRCDIR := ../sdl/src
BUILDDIR   := build
TARGET     := sonicr
OUTPUT     := $(BUILDDIR)/$(TARGET)

GAME_TITLE     := Sonic R
GAME_SUBTITLE1 := Nintendo DS port
GAME_SUBTITLE2 := fan port, not for sale

# Shared sources: everything in ../sdl/src except net/, gles2/ and the files
# the DS replaces.
SDL_REPLACED := $(addprefix $(SDL_SRCDIR)/,$(shell grep -v '^$$' replaced_sources.txt))
SDL_ALL_C    := $(shell find $(SDL_SRCDIR) -name '*.c' -not -path '*/net/*' -not -path '*/gles2/*')
SDL_C        := $(filter-out $(SDL_REPLACED),$(SDL_ALL_C))
NDS_C        := $(shell find $(NDS_SRCDIR) -name '*.c')

# Object paths mirror source paths under build/ (the leading ../ is dropped
# for the shared sources: ../sdl/src/X.c -> build/sdl/src/X.o).
SDL_OBJS := $(patsubst ../%.c,$(BUILDDIR)/%.o,$(SDL_C))
NDS_OBJS := $(patsubst %.c,$(BUILDDIR)/nds/%.o,$(NDS_C))
OBJS     := $(SDL_OBJS) $(NDS_OBJS)

ARCH   := -march=armv5te -mtune=arm946e-s

# No -ffast-math: the shared logic is checked against the PC reference and
# must keep IEEE behaviour (see docs/nds/plan.md, "Numerics").
# The specs file is given when compiling too, not only when linking: nds.h
# checks the platform macros the specs define (libnds 2.x).
CFLAGS := -std=gnu11 -O2 -g $(ARCH) -mthumb -mthumb-interwork \
          $(NDS_SPECS) $(NDS_INC) $(NDS_DEFS) \
          -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-common \
          -Wall -Wno-unused -Wno-parentheses -Wno-strict-aliasing \
          -Wno-unused-result -Wno-misleading-indentation -Wno-array-bounds \
          -Wno-maybe-uninitialized -Wno-type-limits -Wno-stringop-overflow \
          -Wno-unused-but-set-variable -Wno-implicit-fallthrough -Wno-pointer-sign \
          -DARM9 -DSONICR_SDL -DSONICR_NDS -DSONICR_FLOAT32 \
          -DDATA_DIR='"fat:/sonicr"' \
          -I$(NDS_SRCDIR) -I$(SDL_SRCDIR) -I$(LIBNDS)/include

LDFLAGS := $(NDS_SPECS) -g $(ARCH) -mthumb -mthumb-interwork \
           -Wl,--gc-sections -Wl,-Map,$(OUTPUT).map
LIBPATHS := -L$(LIBNDS)/lib $(NDS_LIBP)
# calico (libnds 2.x base: threads, block devices, keypad, ...) is a dependency of
# libnds9 and libfat; the group makes the order of the three irrelevant.
LIBS     := -Wl,--start-group -lfat -lnds9 $(NDS_LIBS) -Wl,--end-group -lm

.PHONY: all clean host-check

all: $(OUTPUT).nds

# The .nds packaging rule (%.nds: %.elf, using GAME_TITLE etc.) comes from
# ds_rules, so it follows whichever libnds is installed.
$(OUTPUT).nds: $(OUTPUT).elf

$(OUTPUT).elf: $(OBJS) | $(BUILDDIR)
	$(CC) $(LDFLAGS) $(OBJS) $(LIBPATHS) $(LIBS) -o $@

$(BUILDDIR):
	mkdir -p $(BUILDDIR)

$(BUILDDIR)/sdl/%.o: ../sdl/%.c | $(BUILDDIR)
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
