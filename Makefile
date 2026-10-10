CC        ?= clang
MINGW_CC  ?= x86_64-w64-mingw32-gcc
PREFIX    ?= /usr/local

CFLAGS    += -std=c11 -O2 -Wall -Wextra -Iinclude
USB_CFLAGS = $(shell pkg-config --cflags libusb-1.0)
USB_LIBS   = $(shell pkg-config --libs libusb-1.0)

WIN_CFLAGS  = -std=c11 -O2 -Wall -Wextra -Iinclude
WIN_LDFLAGS = -shared -static-libgcc
XINPUT_DLLS = build/wine/xinput1_4.dll build/wine/xinput1_3.dll build/wine/xinput9_1_0.dll

.PHONY: all daemon wine clean install

all: daemon wine

daemon: build/gipbridged

wine: $(XINPUT_DLLS) build/wine/xinput-test.exe

build/gipbridged: src/daemon/main.c src/daemon/gip.c src/daemon/gip.h include/gipbridge.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(USB_CFLAGS) -o $@ src/daemon/main.c src/daemon/gip.c $(USB_LIBS) -lpthread

build/wine/%.dll: src/wine/xinput.c src/wine/%.def include/gipbridge.h
	@mkdir -p build/wine
	$(MINGW_CC) $(WIN_CFLAGS) -o $@ src/wine/xinput.c src/wine/$*.def $(WIN_LDFLAGS)

build/wine/xinput-test.exe: tools/xinput-test.c
	@mkdir -p build/wine
	$(MINGW_CC) -std=c11 -O2 -Wall -o $@ $<

install: build/gipbridged
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 build/gipbridged $(DESTDIR)$(PREFIX)/bin/gipbridged

clean:
	rm -rf build
