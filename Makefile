PREFIX  ?= /usr/local
CC      ?= cc
CFLAGS  ?= -O2
CFLAGS  += -Wall -Wextra
LIBS     = -lX11 -lXrender -lXi -lXcomposite -lXdamage -lXfixes

izoom: izoom.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ izoom.c $(LIBS)

install: izoom
	install -Dm755 izoom $(DESTDIR)$(PREFIX)/bin/izoom

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/izoom

clean:
	rm -f izoom

.PHONY: install uninstall clean
