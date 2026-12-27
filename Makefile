PREFIX  ?= /usr/local
CC      ?= cc
CFLAGS  ?= -O2
CFLAGS  += -Wall -Wextra
LIBS     = -lX11 -lXrender -lXi -lXcomposite -lXdamage -lXfixes -lXrandr -lm

i3-zoomer: i3-zoomer.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ i3-zoomer.c $(LIBS)

install: i3-zoomer
	install -Dm755 i3-zoomer $(DESTDIR)$(PREFIX)/bin/i3-zoomer

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/i3-zoomer

clean:
	rm -f i3-zoomer

.PHONY: install uninstall clean
