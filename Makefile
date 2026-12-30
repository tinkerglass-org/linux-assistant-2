# SPDX-License-Identifier: GPL-3.0-only
# make            build the bridge and the DLL into build/
# make container  the same in a container (Docker or Podman), without installing compilers
# make test       run the DLL in Wine against an imitated device
CC ?= cc
MINGW_CC ?= i686-w64-mingw32-gcc
CFLAGS ?= -O2
CONTAINER ?= $(shell command -v podman || command -v docker)
WARNINGS = -std=gnu11 -Wall -Wextra -Wno-missing-field-initializers
USB_CFLAGS = $(shell pkg-config --cflags libusb-1.0)
USB_LIBS = $(shell pkg-config --libs libusb-1.0)

all: build/dji-usb-bridge build/libusb0_dji.dll build/test-dll.exe

build/dji-usb-bridge: src/bridge.c src/fake.h src/protocol.h
	@mkdir -p build
	$(CC) $(WARNINGS) $(CFLAGS) $(USB_CFLAGS) -o $@ $< $(USB_LIBS) -lpthread

build/libusb0_dji.dll: src/libusb0_dji.c src/firmware.c src/firmware.h src/protocol.h src/usb_abi.h
	@mkdir -p build
	$(MINGW_CC) $(WARNINGS) -O2 -shared -static-libgcc -s -o $@ $(filter %.c,$^) -lws2_32 -luser32

build/test-dll.exe: test/test-dll.c src/usb_abi.h build/libusb0_dji.dll
	$(MINGW_CC) $(WARNINGS) -O2 -static-libgcc -s -o $@ $< build/libusb0_dji.dll -luser32

container:
	$(CONTAINER) build --output type=local,dest=build .

test:
	WINEPREFIX=$(CURDIR)/build/wine WINEDEBUG=-all WINEDLLOVERRIDES="mshtml=;mscoree=;winemenubuilder.exe=d" \
		build/dji-usb-bridge --fake wine build/test-dll.exe

clean:
	rm -rf build

.PHONY: all container test clean
