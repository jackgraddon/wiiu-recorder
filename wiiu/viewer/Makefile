# wiiu-recorder Viewer: optional Wii U Menu app (.wuhb) to browse recordings made by the plugin.
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
APP_NAME      := Riiplay
APP_SHORTNAME := Riiplay
APP_AUTHOR    := jackgraddon
# brand images, made from assets/brand/*.svg by `make -C desktop brand`
APP_ICON       := $(TOPDIR)/assets/brand/icon.png
APP_TV_SPLASH  := $(TOPDIR)/assets/brand/splash-tv.png
APP_DRC_SPLASH := $(TOPDIR)/assets/brand/splash-drc.png
include $(DEVKITPRO)/wut/share/wut_rules

TARGET   := wiiu-recorder-viewer
BUILD    := build
SOURCES  := source
# icons are embedded as PNGs pre-rendered from assets/icons/*.svg (see source/icon_assets.h)
INCLUDES := source ../../codec/include

CFLAGS   := -g -Wall -O2 -ffunction-sections $(MACHDEP) $(INCLUDE) -D__WIIU__ -D__WUT__ -I$(DEVKITPRO)/portlibs/wiiu/include/SDL2
ASFLAGS  := -g $(ARCH)
LDFLAGS   = -g $(ARCH) $(RPXSPECS) -Wl,-Map,$(notdir $*.map)
LIBS     := -lSDL2_ttf -lSDL2_image -lfreetype -lharfbuzz -lpng -ljpeg -lwebp -lbz2 -lz -lbrotlidec -lbrotlicommon -lSDL2 -lwut -lm
LIBDIRS  := $(PORTLIBS) $(WUT_ROOT)

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export VPATH   := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)
CFILES         := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
export LD      := $(CXX)
export OFILES  := $(CFILES:.c=.o)
export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
.PHONY: $(BUILD) clean all
all: $(BUILD)
$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile
clean:
	@rm -fr $(BUILD) $(TARGET).rpx $(TARGET).wuhb $(TARGET).elf
else
DEPENDS := $(OFILES:.o=.d)
all: $(OUTPUT).wuhb
$(OUTPUT).wuhb: $(OUTPUT).rpx
$(OUTPUT).rpx: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)
-include $(DEPENDS)
endif
