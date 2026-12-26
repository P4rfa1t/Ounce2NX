.DEFAULT_GOAL := all
.DELETE_ON_ERROR:

DEVKITPRO ?= /opt/devkitpro
export DEVKITPRO
include $(DEVKITPRO)/libnx/switch_rules

OUTPUT ?= ../../build/O2N-Cheats
LIBTESLA ?= ../../external/libtesla
COMMON := $(addprefix .build/,storage.o cheats_ini.o catalog.o)
NRO_OBJECTS := .build/main.o $(COMMON)
OVL_OBJECTS := .build/overlay.o .build/live.o $(COMMON)
ARCH := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
COMMON_FLAGS := -O2 -Wall -Wextra $(ARCH) -ffunction-sections -fdata-sections
CFLAGS := -std=gnu11 $(COMMON_FLAGS)
# The checked-out libtesla uses std::bit_cast.
CXXFLAGS := -std=c++20 $(COMMON_FLAGS) -fno-exceptions
CPPFLAGS += -D__SWITCH__ -isystem $(LIBNX)/include
LDFLAGS := $(ARCH) -specs=$(LIBNX)/switch.specs -Wl,--gc-sections
LDLIBS := -L$(LIBNX)/lib -lnx -lm

.PHONY: all ovl
all: $(OUTPUT).nro
ovl: $(OUTPUT).ovl

$(OUTPUT).nro: .build/O2N-Cheats.elf .build/O2N-Cheats.nacp
	mkdir -p $(dir $@)
	elf2nro $< $@ --nacp=.build/O2N-Cheats.nacp

$(OUTPUT).ovl: .build/O2N-Cheats-overlay.elf .build/O2N-Cheats.nacp
	mkdir -p $(dir $@)
	elf2nro $< $@ --nacp=.build/O2N-Cheats.nacp

.build/O2N-Cheats.nacp: Makefile | .build
	nacptool --create "O2N-Cheats" "Ounce2NX" "1.1.0" $@

.build/O2N-Cheats.elf: $(NRO_OBJECTS)
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

.build/O2N-Cheats-overlay.elf: $(OVL_OBJECTS)
	$(CXX) $(LDFLAGS) -Wl,--wrap=setMakeLanguage $^ $(LDLIBS) -o $@

# Match the upstream loop template's forward declaration. Keep libtesla's
# checkout intact and use its own renderer and font handling.
.build/tesla.hpp: $(LIBTESLA)/include/tesla.hpp Makefile | .build
	sed 's/static inline int loop(int argc, char\*\* argv)/inline int loop(int argc, char** argv)/' $< > $@

.build/overlay.o: overlay.cpp .build/tesla.hpp $(LIBTESLA)/include/stb_truetype.h Makefile | .build
	$(CXX) $(CPPFLAGS) -isystem .build -isystem $(LIBTESLA)/include $(CXXFLAGS) -MMD -MP -c $< -o $@

.build/%.o: %.c Makefile | .build
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

.build:
	mkdir -p $@

-include $(sort $(NRO_OBJECTS:.o=.d) $(OVL_OBJECTS:.o=.d))
