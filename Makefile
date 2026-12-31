# pdwmbar - a GTK4 bar for pdwm
VERSION = 0.1.0
PREFIX ?= /usr
CC ?= cc
PKG_CONFIG ?= pkg-config

PKGS = gtk4 json-glib-1.0 x11 xext
CFLAGS ?= -O2 -g
# kept apart from CFLAGS so "make CFLAGS=..." (makepkg, sanitizers) still works
BAR_CFLAGS = -std=gnu11 -Wall -Wextra -Wno-unused-parameter -DVERSION=\"$(VERSION)\" \
	     $(shell $(PKG_CONFIG) --cflags $(PKGS))
BAR_LIBS = $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm

SRC = src/main.c src/bar.c src/ipc.c src/blocks.c src/blockcfg.c src/tray.c \
      src/profiles.c src/conf.c src/x11.c src/xembed.c src/audio.c
OBJ = $(SRC:.c=.o) src/resources.o

all: pdwmbar

%.o: %.c
	$(CC) $(BAR_CFLAGS) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

src/resources.c: data/pdwmbar.gresource.xml data/style.css $(wildcard data/icons/scalable/actions/*.svg)
	glib-compile-resources --sourcedir=data --generate-source --target=$@ $<

$(OBJ): src/pdwmbar.h

src/blocks.o src/blockcfg.o src/conf.o: src/blockcfg.h

pdwmbar: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDFLAGS) $(BAR_LIBS)

# unit tests, no X needed
test: tests/test_blockcfg tests/test_traymenu
	./tests/test_blockcfg
	./tests/test_traymenu

tests/test_blockcfg: tests/test_blockcfg.c src/blockcfg.c src/blockcfg.h
	$(CC) -std=gnu11 -Wall -Wextra -g -Isrc -o $@ tests/test_blockcfg.c src/blockcfg.c

tests/test_traymenu: tests/test_traymenu.c src/tray.c src/pdwmbar.h
	$(CC) $(BAR_CFLAGS) $(CFLAGS) -Isrc -o $@ tests/test_traymenu.c $(BAR_LIBS)

# runs pdwmbar on a virtual screen against a fake pdwm (needs Xvfb, xprop,
# xdotool, python3 and dbus-run-session)
check-x: pdwmbar tests/sni_item tests/xembed_icon
	SNI_ITEM=./tests/sni_item XEMBED_ICON=./tests/xembed_icon sh tests/test_xvfb.sh ./pdwmbar

tests/xembed_icon: tests/xembed_icon.c
	$(CC) -std=gnu11 -Wall -g -o $@ $< $(shell $(PKG_CONFIG) --cflags --libs x11)

tests/sni_item: tests/sni_item.c
	$(CC) -std=gnu11 -Wall -Wno-unused-parameter -g -o $@ $< $(shell $(PKG_CONFIG) --cflags --libs gio-2.0)

install: pdwmbar
	install -Dm755 pdwmbar $(DESTDIR)$(PREFIX)/bin/pdwmbar
	install -Dm644 data/style.css $(DESTDIR)$(PREFIX)/share/pdwmbar/style.css
	install -Dm644 data/pdwmbar.conf $(DESTDIR)$(PREFIX)/share/pdwmbar/pdwmbar.conf
	install -Dm644 README.md $(DESTDIR)$(PREFIX)/share/doc/pdwmbar/README.md

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/pdwmbar
	rm -rf $(DESTDIR)$(PREFIX)/share/pdwmbar $(DESTDIR)$(PREFIX)/share/doc/pdwmbar

clean:
	rm -f pdwmbar src/*.o src/resources.c tests/test_blockcfg tests/sni_item tests/xembed_icon

.PHONY: all test check-x install uninstall clean
