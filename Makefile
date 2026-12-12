.POSIX:

PREFIX = /usr/local
X11BASE = /usr/X11R6
LOCALBASE = /usr/local
CC = cc
CPPFLAGS = -I$(X11BASE)/include -I$(LOCALBASE)/include
CFLAGS = -std=c99 -O2 -Wall -Wextra -Wpedantic
LDFLAGS = -L$(X11BASE)/lib -L$(LOCALBASE)/lib
LDLIBS = -lX11 -lpng -lm

all: sentex

sentex: sentex.o
	$(CC) $(LDFLAGS) -o $@ sentex.o $(LDLIBS)

sentex.o: sentex.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -c sentex.c

install: sentex
	mkdir -p $(DESTDIR)$(PREFIX)/bin
	install -m 755 sentex $(DESTDIR)$(PREFIX)/bin/sentex

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/sentex

clean:
	rm -f sentex sentex.o

.PHONY: all install uninstall clean
