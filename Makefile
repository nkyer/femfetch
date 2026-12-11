CC      ?= cc
CFLAGS  ?= -O2
PREFIX  ?= /usr
DATADIR ?= $(PREFIX)/share/femfetch

femfetch: femfetch.c
	$(CC) $(CFLAGS) -std=gnu11 -O3 -Wall -DDATADIR='"$(DATADIR)"' $(LDFLAGS) -o $@ $<

install: femfetch
	install -Dm755 femfetch $(DESTDIR)$(PREFIX)/bin/femfetch
	install -Dm644 preinstall/config.txt $(DESTDIR)$(DATADIR)/preinstall/config.txt
	install -Dm644 preinstall/art.txt $(DESTDIR)$(DATADIR)/preinstall/art.txt
	install -d $(DESTDIR)$(DATADIR)/preinstall/arts
	for f in preinstall/arts/*; do \
		if [ -f "$$f" ]; then install -Dm644 "$$f" "$(DESTDIR)$(DATADIR)/preinstall/arts/$$(basename "$$f")"; fi; \
	done

clean:
	rm -f femfetch

.PHONY: install clean
