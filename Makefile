#---------------------------------------------------------------------------------
# Book Bridge 3DS
#   make        builds bookbridge.3dsx   (Homebrew Launcher)
#   make cia    builds bookbridge.cia    (installable; needs makerom and bannertool on PATH)
#   make clean
# PC tests (no devkitPro needed):  make -C tests test
#---------------------------------------------------------------------------------
.SUFFIXES:
ifeq ($(strip $(DEVKITARM)),)
$(error Set DEVKITARM, e.g. export DEVKITARM=/opt/devkitpro/devkitARM)
endif
TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

TARGET   := bookbridge
BUILD    := build
SOURCES  := src src/core src/platform/3ds src/ui third_party/cjson third_party/quirc
INCLUDES := src/core src/platform/3ds src/ui third_party/cjson third_party/quirc third_party/stb

APP_TITLE       := Book Bridge
APP_DESCRIPTION := Move books between KOReader and the 3DS
APP_AUTHOR      := nathaliafab
# Version of the .cia (shown in FBI / the HOME menu). Raise it for every release: the console only treats
# an install as an update when the version is higher than the installed one.
VERSION         := 1.1.0
VERSION_PARTS   := $(subst ., ,$(VERSION))
# header 0x2040 + certificates 0xA00 + ticket 0x380 + 0x1DC into the TMD
CIA_VERSION_OFFSET := 12188
ICON            := meta/icon.png

# Heading font via mkbcfnt (tex3ds); without it the system font is used.
HAVE_MKBCFNT := $(if $(shell command -v mkbcfnt 2>/dev/null),yes,)
ifneq ($(HAVE_MKBCFNT),)
FONT_DEFS := -DBB_HAVE_FONT
endif

ARCH     := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS   := -g -Wall -Wextra -O2 -mword-relocations -ffunction-sections $(ARCH) -std=gnu11 \
            -DCJSON_NESTING_LIMIT=32 -D__3DS__ -DBB_VERSION=\"$(VERSION)\" $(FONT_DEFS) $(INCLUDE)
ASFLAGS  := -g $(ARCH)
LDFLAGS   = -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)
# order matters: curl before mbedtls, libctru last
LIBS     := -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lctru -lm
LIBDIRS  := $(PORTLIBS) $(CTRULIB)

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export VPATH   := $(foreach d,$(SOURCES),$(CURDIR)/$(d))
export DEPSDIR := $(CURDIR)/$(BUILD)
export LD      := $(CC)
export OFILES  := $(patsubst %.c,%.o,$(foreach d,$(SOURCES),$(notdir $(wildcard $(d)/*.c))))
export INCLUDE := $(foreach d,$(INCLUDES),-I$(CURDIR)/$(d)) $(foreach d,$(LIBDIRS),-I$(d)/include) -I$(CURDIR)/$(BUILD)
ifneq ($(HAVE_MKBCFNT),)
export OFILES += fredoka.bin.o
endif
export LIBPATHS := $(foreach d,$(LIBDIRS),-L$(d)/lib)
export APP_ICON := $(TOPDIR)/$(ICON)
export _3DSXDEPS := $(OUTPUT).smdh
export _3DSXFLAGS += --smdh=$(OUTPUT).smdh

.PHONY: all cia clean
all: $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
$(BUILD):
	@mkdir -p $@

# CIA = the same .elf + icon + banner + descriptor meta/app.rsf
cia: all
	bannertool makebanner -i meta/banner.png -a meta/banner.wav -o $(BUILD)/banner.bnr
	makerom -f cia -o $(BUILD)/$(TARGET).cia -elf $(TARGET).elf -rsf meta/app.rsf -icon $(TARGET).smdh \
	        -banner $(BUILD)/banner.bnr -exefslogo -target t \
	        -major $(word 1,$(VERSION_PARTS)) -minor $(word 2,$(VERSION_PARTS)) -micro $(word 3,$(VERSION_PARTS))
	@set -- $(VERSION_PARTS); want=$$(($$1 * 1024 + $$2 * 16 + $$3)); \
	set -- $$(od -An -tu1 -j$(CIA_VERSION_OFFSET) -N2 $(BUILD)/$(TARGET).cia); got=$$(($$1 * 256 + $$2)); \
	if [ $$got -ne $$want ]; then \
	    echo "error: makerom wrote version $$got instead of $$want ($(VERSION)). Run: docker compose build" >&2; \
	    exit 1; \
	fi
	mv $(BUILD)/$(TARGET).cia $(TARGET).cia

clean:
	rm -fr $(BUILD) $(TARGET).3dsx $(TARGET).cia $(TARGET).smdh $(TARGET).elf
else
$(OUTPUT).3dsx : $(OUTPUT).elf $(_3DSXDEPS)
$(OUTPUT).elf  : $(OFILES)
$(OUTPUT).smdh : $(APP_ICON) $(TOPDIR)/Makefile
	@smdhtool --create "$(APP_TITLE)" "$(APP_DESCRIPTION)" "$(APP_AUTHOR)" $(APP_ICON) $@
ifneq ($(HAVE_MKBCFNT),)
fredoka.bin: $(TOPDIR)/data/Fredoka-SemiBold.ttf $(TOPDIR)/data/fredoka_chars.txt
	@echo font $(notdir $<)
	@mkbcfnt -o $@ -s 24 -w $(TOPDIR)/data/fredoka_chars.txt $<
%.bin.o %_bin.h: %.bin
	@echo $(notdir $<)
	@$(bin2o)
ui.o: fredoka_bin.h
endif
updater.o: $(TOPDIR)/Makefile
# vendored code: do not touch it, just silence its warnings
decode.o identify.o quirc.o version_db.o cJSON.o: CFLAGS += -w
-include $(OFILES:.o=.d)
endif
