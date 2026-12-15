# Switch build of the recompiled game: avp2.nro (runtime + the lifted lithtech.exe, cshell.dll, object.lto, d3d.ren +
# the deko3d backend and the Switch platform layer). Needs devkitPro (devkitA64, libnx, deko3d, uam).
#   C:\devkitPro\msys2\usr\bin\bash.exe -lc "cd <this folder> && export DEVKITPRO=/opt/devkitpro && make -j8"
# LIFTED / MODULES: the folders with the translated code.
# The game files are NOT part of the NRO: copy your own AVP2 folder to sdmc:/avp2.
ifeq ($(strip $(DEVKITPRO)),)
$(error "Set DEVKITPRO, e.g. export DEVKITPRO=/opt/devkitpro")
endif
TOP      := $(abspath $(CURDIR)/../..)
RUNTIME  := $(TOP)/runtime
SWITCH   := $(TOP)/switch
# GAME=ph builds the expansion Primal Hunt: avp2ph.nro, game folder sdmc:/avp2ph (what differs: runtime/rt_game.h)
GAME     ?=
ifeq ($(GAME),ph)
NAME     := avp2ph
TITLE    := AvP2: Primal Hunt (recompiled)
GDEF     := -DGAME_PH
L        := $(TOP)/work/avp2ph/exe
WRAPS    := f_0042eca0 f_00419fa0 f_11006fd0 f_1107fac0 f_1114ab20 f_11067f80
OUTPRE   := build_ph
ICON     := icon/icon_ph.jpg
else ifeq ($(GAME),mp)
# AVP2 with the Master Server Patch: only the game code differs
NAME     := avp2mp
TITLE    := AvP2 Multiplayer (recompiled)
GDEF     := -DGAME_MP
L        := $(TOP)/work/$(NAME)/exe
WRAPS    := f_0042bd00 f_00472510 f_00417de0 f_11006b70 f_1107ca50 f_00434290 f_1113e3e0 f_11064390
OUTPRE   := build_mp
ICON     := icon/icon.jpg
else
NAME     := avp2
TITLE    := Aliens vs Predator 2 (recompiled)
GDEF     :=
L        := $(TOP)/work/$(NAME)/exe
WRAPS    := f_0042bd00 f_00472510 f_00417de0 f_11006be0 f_1107a9a0 f_11128800 f_11063b30
OUTPRE   := build
ICON     := icon/icon.jpg
endif
LIFTED   ?= $(L)
MODULES  ?= $(TOP)/work/$(NAME)/cshell $(TOP)/work/$(NAME)/object $(TOP)/work/$(NAME)/d3d
OPT      ?= -O2
VERSION  := $(strip $(shell cat $(TOP)/VERSION))
BUILD    ?= _O2
# BUILD=_O2: a separate object folder per optimisation level
OUT      := $(OUTPRE)$(BUILD)

comma    := ,
PREFIX   := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
CC       := $(PREFIX)gcc
ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
# -fsigned-char: plain char is signed on x86, where the program came from; -fno-strict-aliasing/-fwrapv: lifted code
# is integer-heavy machine code, keep the compiler from assuming C's aliasing and overflow rules
CFLAGS   := -std=gnu11 $(OPT) -g -w $(ARCH) -D__SWITCH__ -fsigned-char -fno-strict-aliasing -fwrapv -ffp-contract=off -ffunction-sections \
            -I$(DEVKITPRO)/libnx/include -I$(RUNTIME) -I$(LIFTED) $(GDEF)
LDFLAGS  := -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,--wrap=abort $(addprefix -Wl$(comma)--wrap=,$(WRAPS)) -Wl,-Map,$(OUT)/$(NAME).map
LIBS     := -L$(DEVKITPRO)/libnx/lib -ldeko3d -lnx -lm

RT_SRCS  := rt.c rt_env.c rt_imports.c rt_bind.c rt_files.c rt_win.c rt_dinput.c rt_render.c rt_thread.c rt_ddraw.c rt_raster.c rt_swr.c rt_rrdump.c rt_audio.c rt_music.c rt_dmusic.c rt_font.c rt_mods.c rt_net.c hook_menu.c
SW_SRCS  := rt_deko3d.c rt_hostswitch.c run_switch.c rt_prof.c rt_audioswitch.c rt_gputhread.c rt_ahead.c

# objects: build/rt/*.o, build/sw/*.o, build/m0/*.o (exe), build/m1.. (modules, in MODULES order)
RT_OBJS  := $(addprefix $(OUT)/rt/,$(RT_SRCS:.c=.o))
SW_OBJS  := $(addprefix $(OUT)/sw/,$(SW_SRCS:.c=.o))
LDIRS    := $(LIFTED) $(MODULES)
N        := $(words $(LDIRS))
IDX      := $(shell seq 1 $(N))
define MODRULES
M$(1)_DIR  := $(word $(1),$(LDIRS))
M$(1)_OBJS := $$(patsubst $$(M$(1)_DIR)/%.c,$(OUT)/m$(1)/%.o,$$(wildcard $$(M$(1)_DIR)/recomp_*.c))
LIFT_OBJS  += $$(M$(1)_OBJS)
$(OUT)/m$(1)/%.o: $$(M$(1)_DIR)/%.c $(RUNTIME)/rt.h $(OUT)/flags.txt
	@mkdir -p $$(dir $$@)
	$$(CC) $$(CFLAGS) -c -o $$@ $$<
endef
$(foreach i,$(IDX),$(eval $(call MODRULES,$(i))))

SHADERS  := romfs/shaders/rr_vsh.dksh romfs/shaders/rr_fsh.dksh romfs/shaders/rrc_fsh.dksh romfs/shaders/rrf0_fsh.dksh romfs/shaders/rrf1_fsh.dksh romfs/shaders/rrf2_fsh.dksh

all: $(NAME).nro

# the lifted code is compiled again when rt.h or the compiler flags change
$(OUT)/flags.txt: FORCE
	@mkdir -p $(dir $@)
	@echo '$(CFLAGS)' | cmp -s - $@ || echo '$(CFLAGS)' > $@

$(OUT)/rt/%.o: $(RUNTIME)/%.c $(wildcard $(RUNTIME)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<
# the backend and the rasterizer front end are hot: always optimised
$(OUT)/rt/rt_raster.o $(OUT)/rt/rt_music.o $(OUT)/sw/rt_deko3d.o: CFLAGS += -O2
$(OUT)/sw/%.o: $(SWITCH)/%.c $(wildcard $(RUNTIME)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

romfs/shaders/rr_vsh.dksh: $(SWITCH)/shaders/rr_vsh.glsl
	@mkdir -p $(dir $@)
	$(DEVKITPRO)/tools/bin/uam -s vert -o $@ $<
romfs/shaders/%_fsh.dksh: $(SWITCH)/shaders/%_fsh.glsl
	@mkdir -p $(dir $@)
	$(DEVKITPRO)/tools/bin/uam -s frag -o $@ $<

$(OUT)/$(NAME).elf: $(RT_OBJS) $(SW_OBJS) $(LIFT_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ $(LIBS)
$(OUT)/$(NAME).nacp: $(TOP)/VERSION
	@mkdir -p $(OUT)
	$(DEVKITPRO)/tools/bin/nacptool --create "$(TITLE)" "avp2recomp" "$(VERSION)" $@
$(NAME).nro: $(OUT)/$(NAME).elf $(OUT)/$(NAME).nacp $(SHADERS) $(ICON)
	$(DEVKITPRO)/tools/bin/elf2nro $< $@ --icon=$(ICON) --nacp=$(OUT)/$(NAME).nacp --romfsdir=romfs

clean:
	rm -rf $(OUT) romfs $(NAME).nro
.PHONY: all clean

# run_switch.c holds the build stamp (__DATE__ __TIME__) logged at startup: compile it on every build so the stamp is the NRO's
$(OUT)/sw/run_switch.o: CFLAGS += -DAPP_VERSION=\"$(VERSION)\"
$(OUT)/sw/run_switch.o: FORCE
FORCE:
.PHONY: FORCE
