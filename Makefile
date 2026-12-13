# Hotline Miami DS - BlocksDS build (DSi mode ROM)
#
#   make            -> HotlineMiamiDS.nds   (needs nitrofs/hm.pak, see tools/build_assets.sh)
#   make -f Makefile.pc   -> headless PC test harness (build/pc/hmpc)

export BLOCKSDS			?= $(if $(wildcard /opt/blocksds/core),/opt/blocksds/core,/opt/wonderful/thirdparty/blocksds/core)
export WONDERFUL_TOOLCHAIN	?= /opt/wonderful
ARM_NONE_EABI_PATH	?= $(WONDERFUL_TOOLCHAIN)/toolchain/gcc-arm-none-eabi/bin/

NAME		:= HotlineMiamiDS
GAME_TITLE	:= Hotline Miami
GAME_SUBTITLE	:= DS / DSi port
GAME_AUTHOR	:= Dennaton Games / Devolver
GAME_ICON	:= icon.bmp

SOURCEDIRS	:= runtime gen
NITROFSDIR	:= nitrofs
ARM7ELF		:= $(BLOCKSDS)/sys/arm7/main_core/arm7_maxmod.elf
# v0.7 ui: stock maxmod ARM7 core + clean exit on the DSi power button (arm7/source/main.c, prebuilt with
#   cd arm7 && make -f <blocksds sdk>/sys/arm7/main_core/Makefile.generic NAME=hm USE_MAXMOD=1)
ifneq ($(wildcard arm7/arm7_hm.elf),)
ARM7ELF		:= arm7/arm7_hm.elf
endif
LIBS		:= -lmm9 -lnds9
LIBDIRS		:= $(BLOCKSDS)/libs/maxmod $(BLOCKSDS)/libs/libnds

BUILDDIR	:= build/nds
ELF		:= build/$(NAME).elf
MAP		:= build/$(NAME).map
ROM		:= $(NAME).nds
SPECS		:= $(BLOCKSDS)/sys/crts/ds_arm9.specs
EXTRADEFS	:=

# 'make TARGET=debug' = DSi ROM with a debug console on the bottom screen
ifeq ($(TARGET),debug)
BUILDDIR	:= build/nds_dbg
ELF		:= build/$(NAME)_dbg.elf
MAP		:= build/$(NAME)_dbg.map
ROM		:= build/$(NAME)_debug.nds
EXTRADEFS	:= -DHM_DEBUGCON -DHM_EMU16 -DHM_TESTSAVE
NITROFSDIR	:= nitrofs_dbg
endif

# v1.7: 'make TARGET=perf' = normal DSi ROM + HM_PERFLOG; timings (logic/draw/present per room, late frames) are appended
# to sd:/data/hotlinemiami/perf.log on the SD card (send that file back)
ifeq ($(TARGET),perf)
BUILDDIR	:= build/nds_perf
ELF		:= build/$(NAME)_perf.elf
MAP		:= build/$(NAME)_perf.map
ROM		:= build/$(NAME)_perf.nds
EXTRADEFS	:= -DHM_PERFLOG
endif

# v1.8: 'make TARGET=emu' = ROM for profiling in an emulator set up like a real DSi (see EMULADOR_DSI.md): normal HUD
# (no debug console), HM_PERFLOG timings, HM_TESTSAVE. In melonDS DSi mode it needs no extra RAM define; with a DS-mode
# emulator that only offers a "big RAM" switch, add -DHM_EMU16 by building with 'make TARGET=emu EMU16=1'.
ifeq ($(TARGET),emu)
BUILDDIR	:= build/nds_emu
ELF		:= build/$(NAME)_emu.elf
MAP		:= build/$(NAME)_emu.map
ROM		:= build/$(NAME)_emu.nds
EXTRADEFS	:= -DHM_PERFLOG -DHM_TESTSAVE
ifeq ($(EMU16),1)
EXTRADEFS	+= -DHM_EMU16
endif
endif

# 'make TARGET=ds' builds a DS-mode (4MB) test ROM, only for emulator testing
ifeq ($(TARGET),ds)
BUILDDIR	:= build/nds_ds
ELF		:= build/$(NAME)_ds.elf
MAP		:= build/$(NAME)_ds.map
ROM		:= build/$(NAME)_dsmode.nds
SPECS		:= $(BLOCKSDS)/sys/crts/ds_arm9.specs
EXTRADEFS	:= -DHM_LOWMEM -DHM_DEBUGCON
endif

# v2.7: locked 30 fps by default for rock-solid pacing on DSi (pass EXTRA60=1 to enable dynamic 60 fps)
ifeq ($(EXTRA60),1)
EXTRADEFS	+= -DHM_ALLOW_60
endif

PREFIX		:= $(ARM_NONE_EABI_PATH)arm-none-eabi-
CC		:= $(PREFIX)gcc
LD		:= $(PREFIX)gcc

SOURCES_C	:= $(filter-out runtime/plat_pc.c,$(wildcard runtime/*.c)) $(wildcard gen/*.c)

DEFINES		:= -D__NDS__ -D__BLOCKSDS__ -DARM9 $(EXTRADEFS)
ARCH		:= -mthumb -mcpu=arm946e-s+nofp
INCLUDEFLAGS	:= -Iruntime -Igen $(foreach path,$(LIBDIRS),-I$(path)/include)
LIBDIRSFLAGS	:= $(foreach path,$(LIBDIRS),-L$(path)/lib)

CFLAGS_COMMON	:= -std=gnu11 -w $(INCLUDEFLAGS) $(DEFINES) $(ARCH) -ffunction-sections -fdata-sections \
		   -ffast-math -fno-math-errno -specs=$(SPECS)
CFLAGS_RT	:= $(CFLAGS_COMMON) -O2
CFLAGS_GEN	:= $(CFLAGS_COMMON) -Os
LDFLAGS		:= $(ARCH) $(LIBDIRSFLAGS) -Wl,-Map,$(MAP) -Wl,--gc-sections -Wl,--wrap=libndsCrash \
		   -Wl,--start-group $(LIBS) -lc -Wl,--end-group -specs=$(SPECS)

OBJS		:= $(addsuffix .o,$(addprefix $(BUILDDIR)/,$(SOURCES_C)))
DEPS		:= $(OBJS:.o=.d)

# ---------------------------------------------------------------------------------------------------------------
# v1.5 CODEGEN (Makefile / section placement owner). Code-generation only: no source behaviour change.
#   CG_ARM          runtime/<name>.c compiled in ARM state (-marm) instead of Thumb
#   CG_O3           runtime/<name>.c compiled -O3
#   CG_GENO2        gen/<name>.c compiled -O2 instead of -Os
#   CG_ITCM_<name>  functions of runtime/<name>.c moved to ITCM (post-compile objcopy rename of .text.<fn>[.clone]
#                   to .itcm.<fn>; the BlocksDS linker script collects .itcm.* into the 32 KB ITCM)
#   CG_ITCM_LIBGCC  libgcc archive members copied to <builddir>/itcm/<m>.itcm.o (the linker script puts every
#                   object whose file name contains ".itcm" into ITCM) = soft-float / divide helpers.
# ARM-state callers reach ITCM with a plain BL (+-32 MB); Thumb callers need a linker veneer (+-4 MB), so the
# ITCM libgcc helpers pay off for ARM-state callers (CG_ARM). Per-object flag stamps => changing a list
# recompiles exactly the affected objects (the objects do not depend on this Makefile otherwise).
# ---------------------------------------------------------------------------------------------------------------
CG			?= 1
CG_ARM			?=
CG_O3			?=
CG_GENO2		?=
CG_ITCM_LIBGCC		?=
CG_REDIR		?=
ifeq ($(CG),0)
CG_ARM			:=
CG_O3			:=
CG_GENO2		:=
CG_ITCM_LIBGCC		:=
endif
-include cg_lists.mk
CG_REDIR		:= $(sort $(CG_REDIR) $(CG_ARM))

LIBGCC		:= $(shell $(CC) $(ARCH) -specs=$(SPECS) -print-libgcc-file-name)
CG_LG_OBJS	:= $(addprefix $(BUILDDIR)/itcm/,$(addsuffix .itcm.o,$(CG_ITCM_LIBGCC)))

cg_rt_fl	= $(CFLAGS_RT) $(if $(filter $(notdir $1),$(CG_ARM)),-marm) $(if $(filter $(notdir $1),$(CG_O3)),-O3) \
		  $(if $(CG_ITCM_$(notdir $1)),-fno-reorder-blocks-and-partition)
cg_gen_fl	= $(CFLAGS_GEN) $(if $(filter $(notdir $1),$(CG_GENO2)),-O2)


.PHONY: all clean FORCE
.SECONDARY:

all: $(ROM)

FORCE:

$(ROM): $(ELF) $(NITROFSDIR)/hm.pak $(GAME_ICON)
	@echo "  NDSTOOL $@"
	@$(BLOCKSDS)/tools/ndstool/ndstool -c $@ -7 $(ARM7ELF) -9 $(ELF) \
		-b $(GAME_ICON) "$(GAME_TITLE);$(GAME_SUBTITLE);$(GAME_AUTHOR)" \
		-d $(NITROFSDIR)

$(ELF): $(OBJS) $(CG_LG_OBJS)
	@echo "  LD      $@"
	@$(LD) -o $@ $(OBJS) $(CG_LG_OBJS) $(LDFLAGS)

$(BUILDDIR)/itcm/%.itcm.o :
	@echo "  ITCM    libgcc($*.o)"
	@mkdir -p $(@D)
	@PREFIX=$(PREFIX) tools/cg_lg.sh $(LIBGCC) $* $@

$(BUILDDIR)/stamp/gen/%.flags: FORCE
	@mkdir -p $(@D)
	@new='$(call cg_gen_fl,$*)'; old=$$(cat $@ 2>/dev/null); [ "$$new" = "$$old" ] || echo "$$new" > $@

$(BUILDDIR)/stamp/runtime/%.flags: FORCE
	@mkdir -p $(@D)
	@new='$(call cg_rt_fl,$*) ITCM: $(CG_ITCM_$*) LG: $(if $(filter $*,$(CG_REDIR)),$(CG_ITCM_LIBGCC))'; old=$$(cat $@ 2>/dev/null); [ "$$new" = "$$old" ] || echo "$$new" > $@

$(BUILDDIR)/gen/%.c.o : gen/%.c $(BUILDDIR)/stamp/gen/%.flags
	@echo "  CC      $<"
	@mkdir -p $(@D)
	@$(CC) $(call cg_gen_fl,$*) -MMD -MP -c -o $@ $<

$(BUILDDIR)/runtime/gm_raster.c.o : runtime/gm_raster.c $(BUILDDIR)/stamp/runtime/gm_raster.flags
	@echo "  CC      $< (ITCM)"
	@mkdir -p $(@D)
	@$(CC) $(call cg_rt_fl,$*) -O3 -mlong-calls -MMD -MP -c -o $@ $<
	@$(if $(CG_ITCM_gm_raster),PREFIX=$(PREFIX) tools/cg_itcm.sh $@ $(CG_ITCM_gm_raster))
	@$(if $(filter gm_raster,$(CG_REDIR)),PREFIX=$(PREFIX) tools/cg_redir.sh $(LIBGCC) $@ $(CG_ITCM_LIBGCC))

$(BUILDDIR)/runtime/%.c.o : runtime/%.c $(BUILDDIR)/stamp/runtime/%.flags
	@echo "  CC      $<$(if $(CG_ITCM_$*), (ITCM fns))"
	@mkdir -p $(@D)
	@$(CC) $(call cg_rt_fl,$*) -MMD -MP -c -o $@ $<
	@$(if $(CG_ITCM_$*),PREFIX=$(PREFIX) tools/cg_itcm.sh $@ $(CG_ITCM_$*))
	@$(if $(filter $*,$(CG_REDIR)),PREFIX=$(PREFIX) tools/cg_redir.sh $(LIBGCC) $@ $(CG_ITCM_LIBGCC))

clean:
	rm -rf build/nds $(ELF) $(MAP) $(ROM)

-include $(DEPS)
