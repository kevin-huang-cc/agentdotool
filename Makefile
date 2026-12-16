# agentdotool — one binary, one daemon per display. No downloads at build time: the wlr protocol
# XMLs are vendored in protocol/ (MIT), the rest come from the wayland-protocols package.
CC      ?= cc
CFLAGS  ?= -O2
# Flags the build needs live in their own variable, so `make CFLAGS=…` adds to them
# instead of replacing them.
ADT_CFLAGS = -std=c11 -Wall -Wextra -Wno-unused-parameter
VERSION ?= 0.1.0
PREFIX  ?= /usr/local
DESTDIR ?=
WLP     := $(shell pkg-config --variable=pkgdatadir wayland-protocols)
PKGS    := wayland-client xkbcommon x11 xtst
ADT_CFLAGS += $(shell pkg-config --cflags $(PKGS)) -Ibuild -DAGENTDOTOOL_VERSION='"$(VERSION)"'
LDLIBS  := $(shell pkg-config --libs $(PKGS))

XML := protocol/wlr-virtual-pointer-unstable-v1.xml \
       protocol/virtual-keyboard-unstable-v1.xml \
       protocol/wlr-data-control-unstable-v1.xml \
       $(WLP)/unstable/xdg-output/xdg-output-unstable-v1.xml \
       $(WLP)/staging/ext-idle-notify/ext-idle-notify-v1.xml
NAMES := $(basename $(notdir $(XML)))
GEN   := $(NAMES:%=build/%.h) $(NAMES:%=build/%.c)
SRC   := src/agentdotool.c src/x11.c $(NAMES:%=build/%.c)

vpath %.xml protocol $(WLP)/unstable/xdg-output $(WLP)/staging/ext-idle-notify

all: agentdotool

build/%.h: %.xml | build
	wayland-scanner client-header $< $@
build/%.c: %.xml | build
	wayland-scanner private-code $< $@
build:
	@mkdir -p build

agentdotool: $(GEN) src/agentdotool.c src/x11.c src/agentdotool.h
	$(CC) $(ADT_CFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(SRC) $(LDLIBS)

build/probe: test/probe.c | build
	$(CC) $(CFLAGS) -o $@ $< $(shell pkg-config --cflags --libs x11 xfixes)

build/owner: test/owner.c | build
	$(CC) $(CFLAGS) -o $@ $< $(shell pkg-config --cflags --libs x11)

check: agentdotool build/probe build/owner
	test/x11.sh
	test/x11-repaste.sh
	test/x11-chord.sh
	test/x11-keep.sh

install: agentdotool
	install -Dm755 agentdotool $(DESTDIR)$(PREFIX)/bin/agentdotool
	install -Dm644 README.md $(DESTDIR)$(PREFIX)/share/doc/agentdotool/README.md
	install -Dm644 LICENSE $(DESTDIR)$(PREFIX)/share/licenses/agentdotool/LICENSE
uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/agentdotool
	rm -rf $(DESTDIR)$(PREFIX)/share/doc/agentdotool $(DESTDIR)$(PREFIX)/share/licenses/agentdotool
clean:
	rm -rf build agentdotool
.PHONY: all check install uninstall clean
