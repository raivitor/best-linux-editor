CC ?= cc
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr/local
VERSION ?= 0.1.0
ARCH ?= $(shell dpkg-architecture -qDEB_HOST_ARCH)

NAME = best-linux-editor
APP_ID = io.github.raivitor.BestLinuxEditor
PKGS = gtk4 sqlite3
BUILD = build
BINARY = $(BUILD)/$(NAME)
PACKAGE = dist/$(NAME)_$(VERSION)_$(ARCH).deb
STAGING = $(BUILD)/package-$(VERSION)-$(ARCH)

CPPFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS))
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wno-unused-parameter
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))

.PHONY: all check check-ui check-package install package print-version

all: $(BINARY)

print-version:
	@printf '%s\n' "$(VERSION)"

$(BINARY): src/editor.c src/session.c src/session.h Makefile
	mkdir -p $(BUILD)
	$(PKG_CONFIG) --atleast-version=4.14 gtk4
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/editor.c src/session.c $(LDLIBS)

$(BUILD)/session-test: tests/session-test.c src/session.c src/session.h Makefile
	mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/session-test.c src/session.c $(LDLIBS)

$(BUILD)/editor-test: tests/editor-test.c src/editor.c src/session.c src/session.h Makefile
	mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -Isrc -o $@ tests/editor-test.c src/session.c $(LDLIBS)

check: $(BINARY) $(BUILD)/session-test $(BUILD)/editor-test
	$(BUILD)/session-test
	$(BUILD)/editor-test -p /editor/draft-title
	desktop-file-validate data/$(APP_ID).desktop

check-ui: $(BUILD)/editor-test
	GDK_BACKEND=x11 GSK_RENDERER=cairo GTK_A11Y=none GSETTINGS_BACKEND=memory \
		xvfb-run -a -s '-screen 0 1024x768x24 -extension GLX' \
		dbus-run-session -- $(BUILD)/editor-test -p /editor/ui

check-package: $(PACKAGE)
	dpkg-deb --contents "$(PACKAGE)" | grep -E '^l.* \./usr/bin/ble -> $(NAME)$$'
	$(STAGING)/usr/bin/ble --help >/dev/null

install: $(BINARY)
	install -Dm755 $(BINARY) "$(DESTDIR)$(PREFIX)/bin/$(NAME)"
	test "$$(readlink "$(DESTDIR)$(PREFIX)/bin/ble")" = "$(NAME)" || \
		ln -sT $(NAME) "$(DESTDIR)$(PREFIX)/bin/ble"
	install -Dm644 data/$(APP_ID).desktop "$(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop"

package: $(PACKAGE)

$(PACKAGE): $(BINARY) data/$(APP_ID).desktop data/control.in Makefile
	mkdir -p "$(dir $@)" $(STAGING)/DEBIAN
	$(MAKE) install PREFIX=/usr DESTDIR="$(CURDIR)/$(STAGING)"
	strip --strip-unneeded $(STAGING)/usr/bin/$(NAME)
	sed -e 's/@VERSION@/$(VERSION)/g' -e 's/@ARCH@/$(ARCH)/g' data/control.in > $(STAGING)/DEBIAN/control
	find $(STAGING) -type d -exec chmod 0755 {} +
	dpkg-deb --root-owner-group --build $(STAGING) $@
