# NSMBWnx.nro, the app people open: nothing from the game in it.  make = Switch 1 (devkitA64 + libnx + switch-curl)   make pc = test program for Linux
# Switch 2: DEVKITPRO=<libounce overlay> make OUT=NSMBWnx-Switch2   (see README.md)
VERSION ?= $(shell cat ../VERSION)
KITDIR := ../runtime/nWiiRuntime/src/platform/switch/kit
GAME_VERSION := $(shell cat ../VERSION_GAME)
OUT ?= NSMBWnx-Switch1
# the Switch 2 app has a 2 in its icon
ICON := $(if $(findstring Switch2,$(OUT)),icon2.jpg,icon.jpg)
SRC := src/app.c src/checks.c
KIT := $(wildcard $(KITDIR)/*.h) ../VERSION ../VERSION_GAME src/app.h src/checks.h src/disc_files.h
WARN := -Wall -Wextra -Wno-missing-field-initializers

ifneq ($(MAKECMDGOALS),pc)
ifeq ($(strip $(DEVKITPRO)),)
$(error DEVKITPRO is not set)
endif
P := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
NX := $(DEVKITPRO)/libnx
PORTLIBS := $(DEVKITPRO)/portlibs/switch
# the libounce overlay has the flags of the Switch 2 CPU
-include $(DEVKITPRO)/libounce/switch2_cpu.mk
ARCH := $(if $(findstring Switch2,$(OUT)),$(SWITCH2_CPU),-march=armv8-a+crc+crypto -mtune=cortex-a57) -mtp=soft -fPIE
TESTDEF := $(if $(TEST),-DSETUP_TEST=$(TEST)) $(if $(TESTREPO),-DREPO='"$(TESTREPO)"' -DASSET_S1='"$(TESTASSET)"' -DASSET_S2='"$(TESTASSET)"') $(if $(API),-DLNX_ALLOW_HTTP -DAPI_BASE='"$(API)"')
endif

$(OUT).nro: $(OUT).elf $(ICON)
	$(DEVKITPRO)/tools/bin/nacptool --create "NSMBWnx" "leleletus" "$(VERSION)" $(OUT).nacp
	$(DEVKITPRO)/tools/bin/elf2nro $< $@ --icon=$(ICON) --nacp=$(OUT).nacp

$(OUT).elf: $(SRC) src/main_switch.c $(KIT) Makefile
	$(P)gcc $(ARCH) -O2 -ffunction-sections $(WARN) -D__SWITCH__ $(TESTDEF) -DAPP_VERSION='"$(VERSION)"' -DGAME_VERSION='"$(GAME_VERSION)"' -I$(KITDIR) -I$(NX)/include -I$(PORTLIBS)/include \
	  $(SRC) src/main_switch.c -o $@ -specs=$(NX)/switch.specs -Wl,--gc-sections -L$(PORTLIBS)/lib -L$(NX)/lib \
	  $$($(PORTLIBS)/bin/aarch64-none-elf-pkg-config --static --libs libcurl 2>/dev/null || echo -lcurl -lz) -lnx -lm

pc: build_pc/setup_pc
build_pc/setup_pc: $(SRC) tests/main_pc.c $(KIT)
	mkdir -p build_pc
	gcc -g -O1 -fsanitize=address,undefined $(WARN) -D_GNU_SOURCE -DLNX_ALLOW_HTTP -I$(KITDIR) -Isrc $(SRC) tests/main_pc.c -o $@ -lcurl -lm -lpthread

clean:
	rm -rf build_pc *.elf *.nacp *.nro
.PHONY: pc clean
