# Portable make; no generated sources or bundled libraries.
CC = cc
CFLAGS = -O2 -std=c99 -Wall -Wextra -Wpedantic
CPPFLAGS =
LDFLAGS =
PREFIX = /usr/local
DESTDIR =
CURL_CFLAGS = `pkg-config --cflags libcurl`
CURL_LIBS = `pkg-config --libs libcurl`
OBJ = src/main.o src/parse.o src/render.o src/fetch.o src/terminal.o src/prefs.o src/forms.o

all: hsml-browser

hsml-browser: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(CURL_LIBS)

.c.o:
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CURL_CFLAGS) -c $< -o $@

$(OBJ): src/hsml.h src/control.h src/forms.h

check: hsml-browser check-forms
	sh tests/check.sh ./hsml-browser
	python3 tests/hsml.py ./hsml-browser

install: hsml-browser
	install -d "$(DESTDIR)$(PREFIX)/bin" "$(DESTDIR)$(PREFIX)/share/man/man1"
	install -m 755 hsml-browser "$(DESTDIR)$(PREFIX)/bin/hsml-browser"
	install -m 644 doc/hsml-browser.1 "$(DESTDIR)$(PREFIX)/share/man/man1/hsml-browser.1"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/hsml-browser" "$(DESTDIR)$(PREFIX)/share/man/man1/hsml-browser.1"

clean:
	rm -f hsml-browser $(OBJ) tests/forms-unit tests/security-unit


check-hsml: hsml-browser
	python3 tests/hsml.py ./hsml-browser

check-forms: hsml-browser
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc tests/forms-unit.c src/forms.c src/parse.c $(LDFLAGS) -o tests/forms-unit
	./tests/forms-unit
	python3 tests/forms.py ./hsml-browser

check-all: check check-security
	python3 tests/parity.py ./hsml-browser
	python3 tests/layout.py ./hsml-browser
	python3 tests/integration.py ./hsml-browser
	python3 tests/controls.py ./hsml-browser
	python3 tests/accessibility.py ./hsml-browser

check-security: hsml-browser
	$(CC) $(CPPFLAGS) $(CFLAGS) $(CURL_CFLAGS) -Isrc tests/security-unit.c src/fetch.c src/parse.c $(LDFLAGS) $(CURL_LIBS) -o tests/security-unit
	./tests/security-unit
