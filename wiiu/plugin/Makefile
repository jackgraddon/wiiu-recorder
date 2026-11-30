# wiiu-recorder: Aroma/WUPS plugin skeleton -> wiiu-recorder.wps
# Build pattern follows the example_plugin Makefile from wiiu-env/WiiUPluginSystem (LGPL-3.0 project).
ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/wups/share/wups_rules

WUT_ROOT   ?= $(DEVKITPRO)/wut
WUPS_ROOT  ?= $(DEVKITPRO)/wups
WUMS_ROOT  ?= $(DEVKITPRO)/wums

TARGET   := wiiu-recorder
BUILD    := build
SOURCES  := source
INCLUDES := source ../../codec/include

# Set CAPTURE_HOOK=1 to register the title-scoped, frame-counting GX2SwapScanBuffers probe.
CAPTURE_HOOK ?= 0

CFLAGS := -g -Wall -O2 -ffunction-sections $(MACHDEP)
CFLAGS += $(INCLUDE) -D__WIIU__ -D__WUT__ -D__WUPS__ \
          -DWIIU_RECORDER_ENABLE_CAPTURE_HOOK=$(CAPTURE_HOOK)
ASFLAGS := -g $(ARCH)
LDFLAGS = -g $(ARCH) $(RPXSPECS) -Wl,-Map,$(notdir $*.map) $(WUPSSPECS)

LIBS    := -lnotifications -lwups -lfunctionpatcher -lwut
# libnotifications installs into $(WUMS_ROOT); EXTRA_LIBDIRS lets a local, uninstalled build be used instead.
LIBDIRS := $(EXTRA_LIBDIRS) $(PORTLIBS) $(WUPS_ROOT) $(WUT_ROOT) $(WUMS_ROOT)

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export VPATH   := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)

CFILES      := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
export LD   := $(CXX) # libwups config items are C++
export OFILES_SRC := $(CFILES:.c=.o)
export OFILES := $(OFILES_SRC)

export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                  -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

.PHONY: $(BUILD) clean all
all: $(BUILD)
$(BUILD):
	@mkdir -p $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).wps $(TARGET).elf $(TARGET).map

else

DEPENDS := $(OFILES:.o=.d)
.PHONY: all
all: $(OUTPUT).wps
$(OUTPUT).wps: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)
-include $(DEPENDS)

endif
