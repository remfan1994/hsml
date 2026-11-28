CC = cc
CFLAGS = -O2 -std=c99 -Wall -Wextra -Wpedantic
CPPFLAGS =
LDFLAGS =
PREFIX = /usr/local
DESTDIR =
PYTHON = python3
TLS_LIBS = -lssl -lcrypto

all: hsmld

hsmld: src/hsmld.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ src/hsmld.c $(TLS_LIBS)

check: hsmld
	$(PYTHON) tests/check.py ./hsmld

install: hsmld
	install -d "$(DESTDIR)$(PREFIX)/sbin" "$(DESTDIR)$(PREFIX)/share/man/man8"
	install -m 755 hsmld "$(DESTDIR)$(PREFIX)/sbin/hsmld"
	install -m 644 doc/hsmld.8 "$(DESTDIR)$(PREFIX)/share/man/man8/hsmld.8"
	install -d "$(DESTDIR)$(PREFIX)/share/doc/hsmld"
	install -m 644 LICENSE "$(DESTDIR)$(PREFIX)/share/doc/hsmld/LICENSE"
	install -m 644 LICENSE-STATUS.txt "$(DESTDIR)$(PREFIX)/share/doc/hsmld/LICENSE-STATUS.txt"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/sbin/hsmld" "$(DESTDIR)$(PREFIX)/share/man/man8/hsmld.8"
	rm -f "$(DESTDIR)$(PREFIX)/share/doc/hsmld/LICENSE" "$(DESTDIR)$(PREFIX)/share/doc/hsmld/LICENSE-STATUS.txt"

clean:
	rm -f hsmld tests/hsmld-fault tests/hsmld-fault.o

# Explicit paired test: unlike check, this cannot silently omit the browser.
check-pair: hsmld
	test -n "$(HSML_BROWSER)" && test -x "$(HSML_BROWSER)"
	HSML_BROWSER="$(HSML_BROWSER)" $(PYTHON) tests/check.py ./hsmld

# Compile a disposable fault-injection binary, never installed.
check-storage-failure:
	$(CC) $(CPPFLAGS) $(CFLAGS) -Dfsync=test_sync -c src/hsmld.c -o tests/hsmld-fault.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) tests/hsmld-fault.o tests/fail-sync.c -o tests/hsmld-fault $(TLS_LIBS)
	$(PYTHON) tests/storage-failure.py ./tests/hsmld-fault

# Requires the matching browser, Python 3 with ssl, and the openssl CLI.
# Creates disposable test-only CA and server keys; no external network.
check-tls: hsmld
	test -n "$(HSML_BROWSER)" && test -x "$(HSML_BROWSER)"
	$(PYTHON) tests/tls.py ./hsmld "$(HSML_BROWSER)"
