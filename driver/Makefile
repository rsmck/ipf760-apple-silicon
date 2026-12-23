# Native CUPS driver for the Canon imagePROGRAF iPF760.
#   make            build the filters and backend (universal arm64 + x86_64)
#   sudo make install

CC      ?= clang
ARCHS   ?= -arch arm64 -arch x86_64
CFLAGS  ?= -O2 -Wall -Wextra -std=c11 -mmacosx-version-min=11.0
LDLIBS  = -lcups -liconv
SRC     = src/rastertoipf760.c src/garo.c src/cpca.c src/buf.c src/data.c src/settings.c src/csc1.c
HDR     = $(wildcard src/*.h)

ROOT          = /Library/Printers/Canon/iPF760Native
PREFIX_FILTER = $(ROOT)/Filter
PREFIX_DATA   = $(ROOT)/data
PREFIX_PPD    = /Library/Printers/PPDs/Contents/Resources
SPOOL         = /Library/Caches/iPF760Native/FreeLayout

FILTERS = build/rastertoipf760 build/ipf760freelayout build/ipf760pdftopdl
BACKEND = build/ipf760
PREFIX_BACKEND = $(ROOT)/Backend
CUPS_BACKEND_DIR = /usr/libexec/cups/backend

all: $(FILTERS) $(BACKEND)

# CUPS backend for ipf760://host[:port][/queue]: LPD on TCP 515
build/ipf760: src/backend_ipf760.c
	@mkdir -p build
	$(CC) $(ARCHS) $(CFLAGS) -o $@ $< -lcups

# Page transform with CoreGraphics, then cgpdftoraster | rastertoipf760
build/ipf760pdftopdl: src/ipf760pdftopdl.c src/ipf760_tables.h
	@mkdir -p build
	$(CC) $(ARCHS) $(CFLAGS) -Wno-unused-function -o $@ src/ipf760pdftopdl.c $(LDLIBS) -framework ApplicationServices -framework CoreFoundation

build/rastertoipf760: $(SRC) $(HDR)
	@mkdir -p build
	$(CC) $(ARCHS) $(CFLAGS) -o $@ $(SRC) $(LDLIBS)

build/ipf760freelayout: src/ipf760freelayout.c
	@mkdir -p build
	$(CC) $(ARCHS) $(CFLAGS) -o $@ $< $(LDLIBS)

# Filters must be owned by root and not writable by others, or cupsd refuses them.
install: $(FILTERS) $(BACKEND)
	install -d -o root -g wheel -m 755 $(PREFIX_FILTER) $(PREFIX_DATA) $(PREFIX_BACKEND)
	install -o root -g wheel -m 755 $(FILTERS) $(PREFIX_FILTER)/
	install -o root -g wheel -m 755 $(BACKEND) $(PREFIX_BACKEND)/
	ln -sf $(PREFIX_BACKEND)/ipf760 $(CUPS_BACKEND_DIR)/ipf760
	install -o root -g wheel -m 644 ppd/CN760N.ppd $(PREFIX_PPD)/CN760N.ppd
	install -d -o root -g wheel -m 755 $(PREFIX_DATA)/tables
	install -o root -g wheel -m 644 data/tables/*.bin $(PREFIX_DATA)/tables/
	install -d -m 777 $(SPOOL)
	@echo "Installed. Add the queue with: lpadmin -p iPF760 -E -v socket://<printer-ip>:9100 -P $(PREFIX_PPD)/CN760N.ppd"
	@echo "Canon's own transport (LPD, TCP 515): lpadmin -p iPF760 -v ipf760://<printer-ip>"

uninstall:
	rm -rf $(ROOT) $(PREFIX_PPD)/CN760N.ppd /Library/Caches/iPF760Native
	rm -f $(CUPS_BACKEND_DIR)/ipf760

clean:
	rm -rf build

.PHONY: all install uninstall clean
