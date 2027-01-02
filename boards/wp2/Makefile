# libfigos.a: figOS built for the CMF Watch Pro 2 with this folder's board layer. The firmware around it (the stub in
# the stock app.bin, and the Rust image entry with the stock bridge, wp2.h) is firmware/ here (firmware/README.md).
# figOS is compiled as its host simulator compiles it (HOST=1: no ESP-IDF; tools/host/Makefile is the reference for
# the source list and flags); the platform layer plays what the simulator's tools/host/src plays, on the watch.
#   make -C boards/wp2 OUT=<dir>     (firmware/shell/build.rs runs it)
FIGOS := $(abspath $(CURDIR)/../..)
OS := $(FIGOS)/components/figos
OUT ?= $(CURDIR)/build
override OUT := $(subst \,/,$(OUT))
CC = arm-none-eabi-gcc
AR = arm-none-eabi-ar
# Cortex-M33 with its single-precision FPU; soft-float calling convention, as the Rust side (thumbv7em-none-eabi)
ARCH = -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -mword-relocations
export ARCH
# no movw/movt for addresses: the app image takes R_ARM_ABS32 relocations only (-mword-relocations), checked by
# wp2apps pack
CFLAGS = $(ARCH) -std=gnu11 -O2 -g -ffunction-sections -fdata-sections -fno-common -DHOST=1 -Dtime=host_time \
         -I$(CURDIR) -I$(FIGOS)/tools/host/stubs -I$(FIGOS)/tools/host/third_party/cJSON \
         -I$(OS)/include -I$(OS)/core -I$(OS)/ui -I$(OS)/sys -I$(OS)/link -I$(OS) $(addprefix -I,$(APP_DIRS)) \
         -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-missing-braces
# FIGOS_LOG=1 firmware/build: figOS's info log too (boards/wp2/rtos.c host_log); ponytail: only rtos.c reads it, so
# touch rtos.c when switching. -O2, not -Os: frames ~10 % faster in the emulator for 80 KB more image
CFLAGS += $(if $(FIGOS_LOG),-DWP2_LOG_INFO)
# the frame loop's rate (sys/os.c; without it 30 a second, the simulator's): the stock composer posts back-pressure it
# (board.c board_lcd_frame waits for the last post), and a still screen still sleeps (host_pace).
# 30, as before 2026-12-20. Tried on the watch that day: a bare 60 (a frame took longer than its period, figOS kept the
# CPU while an app animated: apps lagged, resets more often) and 60 with 30 % of every pass left to the stock
# (touch and the UI less smooth than at 30). The panel is the limit anyway: the stock composer takes ~33 ms to show a
# frame of ~180k px (console fps, @SEND), so 30 is what it can show. Measure (console fps, FIGOS_LOG=1) before
# changing it again. Small frames run at twice this (sys/os.c fig__frame_period: under 8 ms of figOS's thread and the
# display done with the frame inside 15 ms, two in a row); console fps counts them ("loops at 60 Hz"). Not yet
# measured on the watch: if its composer takes a small frame no faster than a whole one, nothing changes
FRAME_HZ ?= 30
CFLAGS += -DFIG_FRAME_HZ=$(FRAME_HZ)
# the LCDC cuts figOS's RGB888 to the panel's RGB565 without a dither: greys are kept grey as they're drawn (core/gfx.h)
CFLAGS += -Dgfx_trunc=1
# opt-in span profiler (SPAN_PROF=1): disabled by default to avoid per-span cycle-counter overhead on the watch
CFLAGS += $(if $(SPAN_PROF),-DFIG_SPAN_PROF)
# the text layers' cache: at most 192 KB on WP2 (taken as it's needed; the glyphs' is apart) to preserve contiguous PSRAM for WAMR linear memory and avoid OOM
CFLAGS += -D'TEXT_LAYER_BUDGET=(192 * 1024)'
# the glyphs' cache: 2 × 128 KB and 1024 places (elsewhere 2 × 192 and 2048). Opening seven apps twice over drew 777 letters with halves of
# 96 KB and 354 with 128, as with 192: most of an opening's first frame is letters drawn again
CFLAGS += -D'ARENA_HALF=(128 * 1024)' -DGSLOTS=1024
# the log ring: 24 KB of the 2.7 MB (figOS's 64 elsewhere)
CFLAGS += -D'LOGRING_SIZE=(24 * 1024)'
# the image's version code (firmware/build --version-code): Settings > About shows it, and the phone reads it (R1H 12) to
# know whether the store has a newer one. 0: not given
FIGOS_BUILD ?= 0
# when it was built, on Settings › About and in the performance report (firmware/build gives it)
FIGOS_STAMP ?= ?
# Wear OS-style neutral surfaces on black (core/theme.c): charcoal #0F1A21 and slate #20272C cards and pills
CFLAGS += -DFIG_WEAR_SURFACES=1

# figOS: drawing, toolkit and system UI (tools/host/Makefile OS_SRCS) without Wi-Fi, figOS Link and QR, which
# the watch does not have (docs/specs/2026-12-19-figos-firmware-design.md, "Non-goals")
OS_SRCS = core/gfx.c core/imu.c core/watch.c core/companion.c core/voice_clip.c core/voice_cmd.c core/jpeg.c core/lz.c core/letters.c core/place.c core/shapes.c core/shapes_ref.c core/arabic.c core/text.c core/text_fonts.c core/theme.c \
          ui/spring.c ui/curved_text.c ui/scaling_list.c ui/icons.c ui/list.c ui/widgets.c ui/pill.c ui/circ.c ui/carousel.c \
          ui/dot_dial.c ui/wheels.c ui/mode_dial.c ui/thermo.c ui/ring.c ui/slices.c ui/pad.c ui/dialog.c ui/sheet.c ui/talkbar.c \
          ui/text_edit.c ui/textview.c ui/link_status.c ui/loading.c ui/phone_ui.c ui/menu.c ui/top_bar.c ui/app_icon.c \
          sys/nav.c sys/rotary.c sys/leds.c sys/os.c sys/home.c sys/qs.c sys/settings_app.c sys/clock.c sys/datetime_ui.c \
          sys/notify.c sys/voice_ui.c sys/type_ui.c sys/power.c sys/launcher.c sys/groups.c sys/tour.c sys/face.c sys/settings_icon.c sys/perm.c sys/recovery.c \
          sys/recovery_ui.c sys/storage_ui.c sys/chats.c sys/recents_ui.c sys/usage.c sys/perf_rec.c sys/gpu_draw.c sys/battery_ui.c sys/charge.c sys/wall.c sys/health_set.c ui/health_menu.c ui/health_page.c sys/store_api.c sys/fig_err.c sys/wasm_apps.c \
          core/recstore.c core/store.c core/logring.c core/hwinfo.c core/cdinfo.c
# the apps that need nothing the watch lacks (Controller and apps/weather need Wi-Fi, Lamp the LEDs; forecast has the
# phone's weather)
APPS = timer alarm calendar gemini level memo flashlight heart activity stress oxygen sleep media dialer workout forecast storage camera
# the watch's Store is private (apps/shop, not in git): built in where its folder is
APPS += $(if $(wildcard $(FIGOS)/apps/shop/shop.c),shop)
APP_DIRS = $(addprefix $(FIGOS)/apps/,$(APPS))
APP_SRCS = $(foreach d,$(APP_DIRS),$(wildcard $(d)/*.c))
PLATFORM_SRCS = $(wildcard $(CURDIR)/*.c)
# The fonts are not in the image: firmware/shell/build.rs packs them into target/figos-fonts.bin, which firmware/build puts
# on NOR after app.bin (blob, read in place), and links their symbols to those addresses. The tail of the
# NOR app partition holds 876 KiB, not every instance: one listed here is not packed; its role draws with the kept
# instance named after the colon (nearest weight and width; sizes lose their optical size). MonaSans is in the table
# but no role uses it.
GSF = GoogleSansFlex
FONT_ALIASES = \
  $(GSF)-w450-wd110-op16:$(GSF)-w450-wd110-op14 \
  $(GSF)-w500-wd110-op20:$(GSF)-w500-wd110-op18 $(GSF)-w500-wd110-op15:$(GSF)-w500-wd110-op18 \
  $(GSF)-w500-wd110-op13:$(GSF)-w500-wd110-op18 $(GSF)-w500-wd110-op12:$(GSF)-w500-wd110-op18 \
  $(GSF)-w500-wd104-op10:$(GSF)-w500-wd110-op18 \
  $(GSF)-w550-wd110-op24:$(GSF)-w550-wd110-op16 $(GSF)-w550-wd110-op14:$(GSF)-w550-wd110-op16 \
  $(GSF)-w599-wd100-op15:$(GSF)-w599-wd100-op18 $(GSF)-w650-wd110-op14:$(GSF)-w650-wd110-op16 \
  $(GSF)-w700-wd104-op10:$(GSF)-w700-wd110-op12 \
  $(GSF)-w580-wd110-op50-tnum:$(GSF)-w550-wd100-op24-tnum $(GSF)-w780-wd110-op50-tnum:$(GSF)-w750-wd100-op24-tnum \
  $(GSF)-w550-wd100-op30-tnum:$(GSF)-w550-wd100-op24-tnum $(GSF)-w750-wd100-op30-tnum:$(GSF)-w750-wd100-op24-tnum \
  $(GSF)-w500-wd110-op40:$(GSF)-w500-wd110-op18 $(GSF)-w520-wd110-op30:$(GSF)-w500-wd110-op18 \
  $(GSF)-w560-wd110-op60-tnum:$(GSF)-w550-wd100-op24-tnum $(GSF)-w760-wd110-op60-tnum:$(GSF)-w750-wd100-op24-tnum \
  MonaSans-Medium:$(GSF)-w500-wd110-op18 MonaSans-SemiBold:$(GSF)-w650-wd110-op16
FONTS = $(addprefix $(OS)/,$(shell sed -n 's/^ *"\(assets\/[^"]*\)".*/\1/p' $(OS)/assets/fonts/fonts.cmake))
# the platform's objects in an archive of their own, which shell/build.rs links whole: out of an ordinary one the linker takes a member only
# for a symbol nothing has defined yet, and the OS's weak board_* defaults (core/watch.c) define them. gpudraw.c was left out
# that way in 0x10039 ("This watch has no GPU"), findphone.c before it. firmware/build checks the image for it
PLATFORM_OBJS = $(patsubst $(CURDIR)/%.c,$(OUT)/platform/%.o,$(PLATFORM_SRCS))
OBJS = $(addprefix $(OUT)/os/,$(notdir $(OS_SRCS:.c=.o))) \
       $(foreach a,$(APPS),$(patsubst $(FIGOS)/apps/$(a)/%.c,$(OUT)/apps/$(a)/%.o,$(wildcard $(FIGOS)/apps/$(a)/*.c))) \
       $(OUT)/cJSON.o $(OUT)/monocypher.o \
       $(patsubst $(WAMR_DIR)/%,$(OUT)/wamr/%.o,$(WAMR_SRCS) $(WAMR_INVOKE)) $(OUT)/wamr/wamr_wp2.o

# Installed apps (sys/wasm_apps.c, design/os/installable-apps.md): WAMR with the options every board uses (wamr.mk),
# for Thumb with the soft-float calling convention, on this folder's platform (wamr/: one thread, no files)
WAMR_DIR := $(FIGOS)/components/wamr
include $(WAMR_DIR)/wamr.mk
WAMR_PLAT_DEF = BH_PLATFORM_WP2
WAMR_TARGET = THUMB
WAMR_SRCS = $(addprefix $(WAMR_DIR)/,$(shell cat $(WAMR_DIR)/srcs.txt)) $(WAMR_CORE)/iwasm/interpreter/wasm_interp_fast.c \
            $(WAMR_CORE)/shared/platform/common/memory/mremap.c
WAMR_INVOKE = $(WAMR_CORE)/iwasm/common/arch/invokeNative_thumb.s
WAMR_INC = -I$(CURDIR)/wamr -I$(WAMR_CORE) -I$(WAMR_CORE)/iwasm/include -I$(WAMR_CORE)/iwasm/common \
           -I$(WAMR_CORE)/iwasm/interpreter -I$(WAMR_CORE)/shared/utils -I$(WAMR_CORE)/shared/mem-alloc \
           -I$(WAMR_CORE)/shared/platform/include
CFLAGS += -I$(WAMR_CORE)/iwasm/include

all: $(OUT)/libfigos.a $(OUT)/libwp2board.a $(OUT)/fonts.txt

$(OUT)/libwp2board.a: $(PLATFORM_OBJS) Makefile
	rm -f $@
	$(AR) rcs $@ $(PLATFORM_OBJS)

$(OUT)/libfigos.a: $(OBJS) Makefile
	rm -f $@
	$(AR) rcs $@ $(OBJS)

# for shell/build.rs: every font file, then "alias <dropped name> <kept name>" lines
FONTS_OUT = $(if $(findstring :,$(OUT)),$(shell cygpath -m $(FONTS)),$(FONTS))
$(OUT)/fonts.txt: Makefile
	@mkdir -p "$(@D)"
	printf '%s\n' $(FONTS_OUT) $(foreach a,$(FONT_ALIASES),"alias $(subst :, ,$(a))") > "$@"

vpath %.c $(OS)/core $(OS)/ui $(OS)/sys
# a header changed (a struct's size): everything that may include it is built again
HDRS = $(wildcard $(OS)/*/*.h) $(foreach d,$(APP_DIRS),$(wildcard $(d)/*.h))
$(OUT)/os/%.o: %.c $(HDRS) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/build.stamp: FORCE
	@mkdir -p $(@D)
	@echo "$(FIGOS_BUILD) $(FIGOS_STAMP)" | cmp -s - $@ || echo "$(FIGOS_BUILD) $(FIGOS_STAMP)" > $@
# proof.c's key (firmware/proof.key, the store's tools/proof-key.js makes it), in a build only its owner's watches may get
# (PROOF=1). Else the image has no secret in it and says so, and the store may give it to anybody (it goes by the build: 0x10041 on).
PROOF ?= 0
$(OUT)/proof_key.h: FORCE
	@mkdir -p $(@D)
	@echo "#define WP2_PROOF_KEY \"$$(test $(PROOF) = 1 && tr -d '\r\n' < $(CURDIR)/firmware/proof.key 2>/dev/null)\"" > $@.new; cmp -s $@.new $@ && rm $@.new || mv $@.new $@
$(OUT)/platform/proof.o: $(OUT)/proof_key.h
$(OUT)/platform/proof.o: CFLAGS += -I$(OUT)
$(OUT)/monocypher.o: $(OS)/third_party/monocypher/monocypher.c Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) -std=gnu11 -Os -ffunction-sections -fdata-sections -c $< -o $@
$(OUT)/os/settings_app.o $(OUT)/platform/board.o $(OUT)/platform/proof.o: $(OUT)/build.stamp
$(OUT)/os/settings_app.o $(OUT)/platform/board.o $(OUT)/platform/proof.o: CFLAGS += -DFIG_FW_BUILD=$(FIGOS_BUILD) -DFIG_FW_STAMP=\"$(FIGOS_STAMP)\"
$(OUT)/apps/%.o: $(FIGOS)/apps/%.c $(HDRS) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/platform/%.o: $(CURDIR)/%.c $(wildcard $(CURDIR)/*.h) $(HDRS) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/cJSON.o: $(FIGOS)/tools/host/third_party/cJSON/cJSON.c Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) -std=gnu11 -Os -ffunction-sections -fdata-sections -DCJSON_NESTING_LIMIT=32 -c $< -o $@
$(OUT)/wamr/%.c.o: $(WAMR_DIR)/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) $(WAMR_CFLAGS) -I$(FIGOS)/tools/host/stubs -c $< -o $@
$(OUT)/wamr/%.s.o: $(WAMR_DIR)/%.s Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) -x assembler-with-cpp -c $< -o $@
$(OUT)/wamr/wamr_wp2.o: $(CURDIR)/wamr/wamr_wp2.c $(CURDIR)/wamr/platform_internal.h Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) $(WAMR_CFLAGS) -I$(FIGOS)/tools/host/stubs -c $< -o $@
clean:
	rm -rf $(OUT)
FORCE:
.PHONY: all clean FORCE
